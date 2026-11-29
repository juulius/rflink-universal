"""RFLink LAN discovery and device-specific OTA credentials.

Only devices answering the native RFLink status API are listed. No network
hosts or secrets are sent to GitHub. Scan scope is limited to private /24s.
"""
from __future__ import annotations
from concurrent.futures import ThreadPoolExecutor, as_completed
import ipaddress
import json
import os
from pathlib import Path
import re
import threading
import secrets
import hashlib
import time
from datetime import datetime, timezone
from urllib.request import Request, build_opener, ProxyHandler, HTTPRedirectHandler
from urllib.error import HTTPError, URLError
from identity_discovery import dns_domain, physical_hostname, find_verified_dns

# Two complete /24 scans were responsible for a >430 MB increase in Python
# RSS on the actual Home Assistant installation. Do not fan out 48 concurrent
# network clients: glibc arenas and thread allocations can remain resident
# even when a scan has finished. Keep enough concurrency for LAN discovery.
DISCOVERY_WORKERS = 12
HEALTH_WORKERS = 4
# Full subnet discovery is a fallback only when a known physical RFLink
# disappears. Limit CPU, sockets and resident memory on Home Assistant OS.
RECOVERY_INTERVAL_SECONDS = 300
RECOVERY_MAX_SUBNETS = 2
HARDWARE_ID = re.compile(r"rf-[0-9a-f]{12}\Z")


def esptool_hardware_id(output):
    """Extract only the efuse MAC from the explicit esptool read-mac command."""
    if not isinstance(output, str):
        return None
    found = re.search(
        r"(?im)^\s*(?:Base\s+)?MAC:\s*([0-9a-f]{2}(?::[0-9a-f]{2}){5})\s*$",
        output)
    return "rf-" + found.group(1).lower().replace(":", "") if found else None
_probe_thread = threading.local()


def _probe_opener():
    """One no-proxy, no-redirect HTTP opener per short-lived scan worker.

    Reuse its handler objects for multiple addresses instead of allocating
    a fresh opener (including an HTTPS handler) for every single host.
    The opener is not shared across threads or retained after pool shutdown.
    """
    opener = getattr(_probe_thread, 'opener', None)
    if opener is None:
        opener = build_opener(ProxyHandler({}), NoRedirect())
        _probe_thread.opener = opener
    return opener

class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None

def local_ip(value):
    try:
        ip = ipaddress.IPv4Address(value)
    except (ipaddress.AddressValueError, ValueError) as exc:
        raise ValueError("Enter a private IPv4 address") from exc
    if not ip.is_private or ip.is_loopback or ip.is_link_local or ip.is_multicast:
        raise ValueError("Only private LAN IPv4 addresses are supported")
    if not any(ip in net for net in (ipaddress.ip_network("10.0.0.0/8"),
                                     ipaddress.ip_network("172.16.0.0/12"),
                                     ipaddress.ip_network("192.168.0.0/16"))):
        raise ValueError("Only RFC1918 LAN addresses are supported")
    return str(ip)

def scan_network(value):
    try:
        network = ipaddress.IPv4Network(value, strict=True)
    except (ValueError, ipaddress.AddressValueError) as exc:
        raise ValueError("Enter a private /24 network, e.g. 192.168.1.0/24") from exc
    if network.prefixlen != 24 or not all(local_ip(str(a)) for a in (network.network_address + 1, network.broadcast_address - 1)):
        raise ValueError("Only a private /24 network may be scanned")
    return str(network)

def probe(ip, timeout=0.6):
    ip = local_ip(ip)
    request = Request("http://" + ip + "/api/status", headers={"Accept": "application/json"})
    with _probe_opener().open(request, timeout=timeout) as response:
        content = response.read(8193)
    if len(content) > 8192:
        return None
    info = json.loads(content)
    if not isinstance(info, dict):
        return None
    board = info.get("board_id")
    version = info.get("firmware")
    fingerprint = info.get("board_hash")
    if not isinstance(board, str) or not board.startswith("rflink-") or not isinstance(version, str) or not isinstance(fingerprint, str):
        return None
    unique = info.get("device_id")
    if isinstance(unique, str) and re.fullmatch(r"rf-[0-9a-f]{12}", unique):
        key = unique
    else:
        # Older native firmware has no physical identity. Do NOT share credentials
        # across two identical board hashes; keep legacy passwords IP-bound.
        key = "ip:" + ip
    expected_name = physical_hostname(key)
    advertised_name = info.get("hostname", "")
    return {"id": key, "ip": ip, "name": "RFLink " + ip,
            "hostname": expected_name if advertised_name == expected_name else "",
            "identity_verified": not key.startswith("ip:"),
            "firmware": version[:80], "board_id": board[:80],
            "board_hash": fingerprint[:80], "online": True,
            "spi_clock_hz": info.get("spi_clock_hz") if type(info.get("spi_clock_hz")) is int and 100000 <= info["spi_clock_hz"] <= 6000000 else None,
            "wifi_connected": info.get("wifi_connected") is True,
            # A new RFLink may expose diagnostics before radio/OTA startup
            # completes. Older images omit this and preserve legacy behavior.
            "startup_complete": info.get("startup_complete")
                if type(info.get("startup_complete")) is bool else None,
            "radio_initialized": info.get("radio_initialized")
                if type(info.get("radio_initialized")) is bool else None}

class DeviceBook:
    def __init__(self, data, on_activity_finished=None):
        # The Builder can schedule best-effort allocator cleanup after probes.
        self._on_activity_finished = on_activity_finished
        self.path = Path(data) / "local" / "devices.json"
        self.lock = threading.RLock()
        self.devices = {}
        self.network = ""
        self.dns_domain = ""
        self.discovery_mdns = "unavailable"
        self.scanning = False
        self.refreshing = False
        self.recovering = False
        self._last_recovery = 0.0
        self._recovery_cursor = 0
        self._recovery_attempts = 0
        self._identity_watchers = set()
        self.error = ""
        self._load()
        # Saved reachability is never trusted across process restarts.
        for item in self.devices.values():
            if isinstance(item, dict): item["online"] = False

    def _load(self):
        try:
            raw = json.loads(self.path.read_text("utf-8"))
            if isinstance(raw, dict):
                self.devices = raw.get("devices", {}) if isinstance(raw.get("devices"), dict) else {}
                # Compatibility with 0.6.0 device books: previously scanned
                # entries that already have an OTA key are managed entries.
                for item in self.devices.values():
                    if isinstance(item, dict) and "managed" not in item:
                        item["managed"] = bool(item.get("key"))
                cidr = raw.get("network", "")
                self.network = scan_network(cidr) if cidr else ""
                self.dns_domain = dns_domain(raw.get("dns_domain", ""))
        except (OSError, ValueError, TypeError):
            self.devices = {}

    def _persist(self):
        self.path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
        self.path.parent.chmod(0o700)
        tmp = self.path.with_suffix(".tmp")
        with tmp.open("w", encoding="utf-8") as fp:
            json.dump({"network": self.network, "dns_domain": self.dns_domain,
                       "devices": self.devices}, fp)
            fp.write("\n")
        tmp.chmod(0o600)
        tmp.replace(self.path)

    def _store_found(self, device):
        # Called by both a subnet scan and known-IP probes. Only the actual
        # immutable hardware ID obtained from a prior verified USB flash can
        # complete an automatic enrollment. A matching IP/pinout is NOT proof.
        with self.lock:
            ident = device.get("id", "")
            if HARDWARE_ID.fullmatch(ident) and device.get("identity_verified") is True:
                owners = [obj for obj in self.devices.values()
                          if isinstance(obj, dict) and obj.get("managed") and (
                              obj.get("physical_id") == ident or
                              obj.get("expected_physical_id") == ident)]
                if len(owners) > 1:
                    for owner in owners:
                        owner["online"] = False
                        owner["discovery_hint"] = "duplicate_identity"
                    return
                waiting = [d for d in self.devices.values()
                    if isinstance(d, dict) and d.get("managed") and d.get("configured")
                    and d.get("expected_physical_id") == ident]
                if len(waiting) == 1:
                    saved = waiting[0]
                    if (saved.get("board_id") != device.get("board_id") or
                        saved.get("board_hash") != device.get("board_hash")):
                        saved["discovery_hint"] = "hardware_profile_mismatch"
                        return
                    if saved.get("expected_firmware_version") != device.get("firmware"):
                        saved["discovery_hint"] = "expected_version_mismatch"
                        saved["observed_firmware"] = device.get("firmware", "")
                        self._persist()
                        return
                    # Early network access is useful for diagnosis, but not
                    # evidence that this flashed firmware finished starting.
                    # Wait for the v0.7 startup_complete flag before auto-link.
                    if device.get("startup_complete") is False:
                        saved["discovery_hint"] = "startup_in_progress"
                        saved["observed_firmware"] = device.get("firmware", "")
                        self._persist()
                        return
                    if any(other is not saved and isinstance(other, dict) and
                           other.get("managed") and other.get("physical_id") == ident
                           for other in self.devices.values()):
                        return
                    old_ip = saved.get("ip", "")
                    now = datetime.now(timezone.utc).isoformat(timespec="seconds")
                    saved.update(ip=device["ip"], online=True, physical_id=ident,
                        firmware=device["firmware"], provisioned=True,
                        identity_verified=True, wifi_connected=device.get("wifi_connected", False),
                        last_seen=now, discovery_hint="")
                    if old_ip and old_ip != device["ip"]:
                        saved["previous_ip"] = old_ip
                        saved["ip_updated_at"] = now
                    saved["spi_clock_hz"] = device.get("spi_clock_hz")
                    # A new edit can be staged while an earlier USB write is
                    # awaiting a boot. Only clear pending provisioning if this
                    # exact build revision is still the desired configuration.
                    if saved.get("expected_config_revision", saved.get("config_revision")) == saved.get("config_revision"):
                        saved.pop("provisioning_pending", None)
                    saved.pop("expected_config_revision", None)
                    saved.pop("expected_physical_id", None)
                    saved.pop("expected_since", None)
                    saved.pop("expected_firmware_version", None)
                    saved.pop("observed_firmware", None)
                    self.devices.pop(ident, None)  # Remove old unmanaged discovery only.
                    self._persist()
                    return
            existing = self.devices.get(ident, {})
            for candidate in self.devices.values():
                if isinstance(candidate, dict) and candidate.get("physical_id") == ident:
                    existing = candidate
                    break
            # Do not silently transfer or destroy a saved RFLink OTA secret if
            # another physical board appears at its old IP or with its board hash.
            if existing.get("managed") and existing.get("configured") and (
                existing.get("board_hash") != device.get("board_hash") or
                existing.get("board_id") != device.get("board_id")
            ):
                return
            if existing.get("board_hash") and existing.get("board_hash") != device.get("board_hash"):
                existing.pop("key", None)
            if existing.get("board_id") and existing.get("board_id") != device.get("board_id"):
                existing.pop("key", None)
            new = dict(existing, **device)
            # A fresh, uniquely matched physical ID supersedes a prior
            # identity-collision warning; no other hint is trusted by IP.
            if (HARDWARE_ID.fullmatch(ident) and
                    existing.get("physical_id") == ident and
                    device.get("identity_verified") is True):
                new.pop("discovery_hint", None)
            old_ip = existing.get("ip", "")
            if (old_ip and old_ip != device["ip"] and
                    HARDWARE_ID.fullmatch(ident) and
                    existing.get("physical_id") == ident and
                    existing.get("identity_verified")):
                new["previous_ip"] = old_ip
                new["ip_updated_at"] = datetime.now(timezone.utc).isoformat(timespec="seconds")
            if existing.get("managed") and existing.get("name"):
                new["name"] = existing["name"]
            new["managed"] = bool(existing.get("managed", False))
            new["last_seen"] = datetime.now(timezone.utc).isoformat(timespec="seconds")
            self.devices[existing.get("id", ident)] = new
            new["id"] = existing.get("id", ident)
            if new["id"] != ident:
                self.devices.pop(ident, None)

    def expect_flashing_hardware(self, config_id, physical_id, firmware_version):
        """Record the efuse MAC read from the USB port just flashed.

        Until the matching ID actually answers on the LAN, the dashboard stays
        'Waiting for RFLink', not Online. This record survives Builder restarts.
        """
        if not isinstance(physical_id, str) or not HARDWARE_ID.fullmatch(physical_id):
            raise ValueError("The ESP32-S3 hardware MAC could not be read safely")
        if not isinstance(firmware_version, str) or not 6 <= len(firmware_version) <= 100:
            raise ValueError("Expected firmware version was not supplied")
        with self.lock:
            configured = self.devices.get(config_id)
            if not isinstance(configured, dict) or not configured.get("configured") or not configured.get("managed"):
                raise ValueError("Choose the saved RFLink configuration used for this USB image")
            bound = configured.get("physical_id")
            if bound and bound != physical_id and not str(bound).startswith("ip:"):
                raise ValueError("USB contains a different ESP32 than this RFLink's saved physical identity")
            for key, other in self.devices.items():
                if key == config_id or not isinstance(other, dict) or not other.get("managed"):
                    continue
                if other.get("physical_id") == physical_id or other.get("expected_physical_id") == physical_id:
                    raise ValueError("This ESP32 hardware identity already belongs to another RFLink")
            # Only a completed, identity-checked USB write may transition the
            # expected live hash. Saving a build configuration never does.
            configured["board_hash"] = configured.get("build_board_hash", configured["board_hash"])
            configured["expected_physical_id"] = physical_id
            configured["expected_config_revision"] = configured.get("config_revision")
            configured["expected_firmware_version"] = firmware_version
            configured["expected_since"] = datetime.now(timezone.utc).isoformat(timespec="seconds")
            configured["provisioned"] = True  # USB image was written; runtime is still unverified.
            configured["online"] = False
            configured["discovery_hint"] = "waiting_for_hardware"
            # No cached LAN observation can certify a fresh USB flash. Only a
            # *new* probe following this write may complete the binding.
            self._persist()
            status = self.status()
        self.watch_for_flashing_hardware(config_id)
        return status

    def migrate_verified_ota_identity(self, config_id, hardware_id, firmware_version):
        """Promote an old IP-bound exp.2 record after authenticated OTA validation.

        The caller has verified a different OTA slot, the expected firmware,
        the same board signature and ESP-IDF health state VALID. We do not
        migrate solely because the current DHCP address still responds.
        """
        if not isinstance(hardware_id, str) or not HARDWARE_ID.fullmatch(hardware_id):
            return False
        with self.lock:
            saved = self.devices.get(config_id)
            if not isinstance(saved, dict) or not saved.get("configured") or not saved.get("managed"):
                return False
            old = saved.get("physical_id")
            if old == hardware_id:
                return True
            if old and not str(old).startswith("ip:"):
                raise ValueError("RFLink hardware ID changed unexpectedly during OTA")
            for key, other in self.devices.items():
                if key != config_id and isinstance(other, dict) and other.get("managed") and (
                    other.get("physical_id") == hardware_id or
                    other.get("expected_physical_id") == hardware_id):
                    raise ValueError("OTA hardware ID is already registered to another RFLink")
            saved["physical_id"] = hardware_id
            saved["identity_verified"] = True
            saved["firmware"] = firmware_version
            saved["online"] = True
            saved["provisioned"] = True
            saved["last_seen"] = datetime.now(timezone.utc).isoformat(timespec="seconds")
            saved.pop("discovery_hint", None)
            saved.pop("expected_physical_id", None)
            saved.pop("expected_config_revision", None)
            saved.pop("expected_firmware_version", None)
            saved.pop("expected_since", None)
            # A scanned-but-unmanaged physical device is the same board.
            candidate = self.devices.get(hardware_id)
            if isinstance(candidate, dict) and not candidate.get("managed"):
                saved["ip"] = candidate.get("ip") or saved.get("ip")
                saved["wifi_connected"] = candidate.get("wifi_connected", False)
                self.devices.pop(hardware_id, None)
            self._persist()
            return True

    def watch_for_flashing_hardware(self, config_id):
        """Bounded active discovery; persisted enrollment also survives this timer."""
        with self.lock:
            if config_id in self._identity_watchers:
                return
            self._identity_watchers.add(config_id)
        def watch():
            try:
                for i in range(12):
                    with self.lock:
                        obj = self.devices.get(config_id, {})
                        if not obj.get("expected_physical_id"):
                            break
                    if i % 3 == 0:
                        self.discover()
                    else:
                        self.refresh_known()
                    time.sleep(9)
            finally:
                with self.lock:
                    self._identity_watchers.discard(config_id)
        threading.Thread(target=watch, name="rflink-identity-wait", daemon=True).start()

    def status(self):
        with self.lock:
            values = [{k: v for k, v in obj.items() if k not in ("key", "wifi_password", "board")} | 
                      {"has_key": bool(obj.get("key")),
                       "build_spi_clock_hz": obj.get("board", {}).get("spi", {}).get("clock_hz") if obj.get("configured") else None}
                      for obj in self.devices.values() if isinstance(obj, dict)]
            return {"devices": sorted(values, key=lambda x: x.get("name", "")),
                    "network": self.network, "dns_domain": self.dns_domain,
                    "discovery_mdns": self.discovery_mdns,
                    "scanning": self.scanning,
                    "recovering": self.recovering, "refreshing": self.refreshing,
                    "error": self.error}

    def set_network(self, network, dns_suffix=None):
        # Empty subnet means automatic defaults; DNS suffix can be configured
        # independently without forcing the user to select a /24.
        value = scan_network(network) if network else ""
        suffix = dns_domain(dns_suffix) if dns_suffix is not None else None
        with self.lock:
            self.network = value
            if suffix is not None:
                self.dns_domain = suffix
            self._persist()
        return self.status()

    def add(self, ip):
        ip = local_ip(ip)
        try:
            result = probe(ip, timeout=2)
        except HTTPError as exc:
            raise ValueError(
                f"RFLink at {ip} replied HTTP {exc.code} on /api/status. "
                "Check that the native firmware is running and the API path is correct."
            ) from exc
        except (URLError, TimeoutError, OSError) as exc:
            raise ValueError(
                f"Cannot reach {ip} on HTTP port 80 from the Home Assistant Builder. "
                "Check the IP, VLAN routing and firewall access to TCP/80."
            ) from exc
        except (json.JSONDecodeError, UnicodeDecodeError) as exc:
            raise ValueError(f"Device at {ip} did not return a valid RFLink JSON status.") from exc
        if not result:
            raise ValueError(
                f"An HTTP status was returned by {ip}, but it is not a compatible native "
                "RFLink (expected firmware, board_id and board_hash in /api/status).")
        with self.lock:
            if result.get("identity_verified") is True:
                owners = [item for item in self.devices.values()
                          if isinstance(item, dict) and item.get("managed") and
                          (item.get("physical_id") == result["id"] or
                           item.get("expected_physical_id") == result["id"])]
                if len(owners) > 1:
                    raise ValueError("More than one saved RFLink claims this physical ID")
                if any(item.get("discovery_hint") == "duplicate_identity"
                       for item in owners):
                    raise ValueError("Duplicate physical IDs were detected; resolve the network conflict before linking")
            self._store_found(result)
            # A found physical ID may already belong to a saved configuration
            # whose key is cfg-..., rather than the newly probed rf-... ID.
            # In that case the verified existing device is already managed.
            matching = [
                obj for obj in self.devices.values()
                if isinstance(obj, dict) and
                (obj.get("physical_id") == result["id"] or
                 obj.get("id") == result["id"])
            ]
            if len(matching) != 1:
                raise ValueError("RFLink identity could not be safely associated with one saved device")
            actual = matching[0]
            if (actual.get("ip") != result["ip"] or
                    actual.get("board_id") != result["board_id"] or
                    actual.get("board_hash") != result["board_hash"]):
                raise ValueError("RFLink identity or board profile does not match the saved configuration")
            actual["managed"] = True
            self._persist()
        return self.status()

    def accept_announced_device(self, found):
        """Accept one untrusted mDNS hint only after live HTTP verification.

        A newly flashed or pre-existing device appears as UNMANAGED, with no
        Builder OTA key or automatic ownership. An already paired RFLink may
        update its IP only when identity/profile match and its prior address
        does not simultaneously report the same physical ID.
        """
        ident=found.get("id") if isinstance(found, dict) else None
        if (not isinstance(ident, str) or not HARDWARE_ID.fullmatch(ident) or
                found.get("identity_verified") is not True or
                not self._safe_ip(found.get("ip", "")) or
                not found.get("board_id") or not found.get("board_hash")):
            return False
        with self.lock:
            owners=[item for item in self.devices.values()
                    if isinstance(item, dict) and item.get("managed") and (
                        item.get("physical_id")==ident or
                        item.get("expected_physical_id")==ident)]
            if len(owners)>1:
                return False
            old=owners[0] if owners else self.devices.get(ident)
            previous=old.get("ip", "") if isinstance(old,dict) else ""
            if old and (old.get("board_id")!=found["board_id"] or
                        old.get("board_hash")!=found["board_hash"] or
                        old.get("discovery_hint")=="duplicate_identity"):
                return False
        if previous and previous!=found["ip"] and self._safe_ip(previous):
            try:
                observed=probe(previous,timeout=1)
            except (OSError,ValueError):
                observed=None
            if (isinstance(observed,dict) and observed.get("id")==ident and
                    observed.get("board_id")==found["board_id"] and
                    observed.get("board_hash")==found["board_hash"]):
                with self.lock:
                    for device in self.devices.values():
                        if isinstance(device,dict) and (
                            device.get("id")==ident or
                            (device.get("managed") and (
                                device.get("physical_id")==ident or
                                device.get("expected_physical_id")==ident))):
                            device["online"]=False
                            device["discovery_hint"]="duplicate_identity"
                    self._persist()
                return False
        with self.lock:
            # Inventory may have changed during the verification probe.
            now=[item for item in self.devices.values()
                 if isinstance(item,dict) and item.get("managed") and (
                     item.get("physical_id")==ident or
                     item.get("expected_physical_id")==ident)]
            if len(now)>1 or (now and (now[0].get("board_id")!=found["board_id"]
                or now[0].get("board_hash")!=found["board_hash"]
                or now[0].get("discovery_hint")=="duplicate_identity")):
                return False
            found["hostname"] = physical_hostname(ident)
            self._store_found(found)
            self._persist()
            return True

    @staticmethod
    def _name(value):
        if not isinstance(value, str) or not 1 <= len(value.strip()) <= 48:
            raise ValueError("Enter a device name (1-48 characters)")
        if any(ord(char) < 32 for char in value):
            raise ValueError("Device name contains an invalid control character")
        return value.strip()

    def adopt(self, device_id, name):
        name = self._name(name)
        with self.lock:
            if not isinstance(device_id, str) or device_id not in self.devices:
                raise ValueError("Select a discovered RFLink first")
            device = self.devices[device_id]
            if not device.get("online"):
                raise ValueError("RFLink must be online for first adoption")
            device["name"] = name
            device["managed"] = True
            self._persist()
        return self.status()

    def rename(self, device_id, name):
        name = self._name(name)
        with self.lock:
            if device_id not in self.devices or not self.devices[device_id].get("managed"):
                raise ValueError("Device is not managed")
            self.devices[device_id]["name"] = name
            self._persist()
        return self.status()

    def remove(self, device_id):
        with self.lock:
            if device_id not in self.devices:
                raise ValueError("RFLink not found")
            del self.devices[device_id]
            self._persist()
        return self.status()

    def create_config(self, name, board, board_hash, ssid, wifi_password, ota_key, firmware="current"):
        name = self._name(name)
        if not isinstance(ssid, str) or not 1 <= len(ssid.encode("utf-8")) <= 32:
            raise ValueError("Enter a Wi-Fi SSID (1-32 bytes)")
        if not isinstance(wifi_password, str) or not 8 <= len(wifi_password) <= 63:
            raise ValueError("Enter a Wi-Fi password of 8-63 characters")
        if not isinstance(ota_key, str) or not 20 <= len(ota_key) <= 64:
            raise ValueError("OTA password must be 20-64 characters")
        if any(ord(ch) < 32 for ch in (ssid + wifi_password + ota_key)):
            raise ValueError("Credentials contain control characters")
        if not isinstance(board, dict) or not isinstance(board_hash, str) or not re.fullmatch(r"[0-9a-f]{8}", board_hash):
            raise ValueError("Invalid board configuration")
        if firmware != "current" and not (
            isinstance(firmware,dict) and isinstance(firmware.get("tag"),str) and
            isinstance(firmware.get("sha"),str) and isinstance(firmware.get("release_id"),int) and
            isinstance(firmware.get("repo"),str)):
            raise ValueError("Firmware must be current source or a verified published release")
        with self.lock:
            ident = "cfg-" + secrets.token_hex(9)
            while ident in self.devices:
                ident = "cfg-" + secrets.token_hex(9)
            item = {"id": ident, "name": name, "ip": "", "online": False,
                    "managed": True, "configured": True, "provisioned": False,
                    "firmware": "", "firmware_choice": firmware,
                    "board_id": board["board_id"], "board_hash": board_hash,
                    "board": board, "wifi_ssid": ssid, "wifi_password": wifi_password,
                    "key": ota_key, "config_revision": secrets.token_hex(8), "created_at": datetime.now(timezone.utc).isoformat(timespec="seconds")}
            self.devices[ident] = item
            self._persist()
            return {"device_id": ident, "name": name, "has_key": True, "board_hash": board_hash}

    def get_config(self, device_id):
        with self.lock:
            item = self.devices.get(device_id)
            if not isinstance(item,dict) or not item.get("configured"):
                raise ValueError("Select a configured RFLink device")
            config = dict(item)
            config["installed_board_hash"] = item.get("board_hash")
            config["board_hash"] = item.get("build_board_hash", item.get("board_hash"))
            return config

    def config_public(self, device_id):
        item = self.get_config(device_id)
        return {"device_id": device_id, "name": item["name"], "board": item["board"],
                "board_hash": item["board_hash"], "installed_board_hash": item.get("installed_board_hash"),
                "provisioning_pending": bool(item.get("provisioning_pending")), "wifi_ssid": item["wifi_ssid"],
                "wifi_password_saved": bool(item.get("wifi_password")),
                "ota_password_saved": bool(item.get("key")),
                "firmware_choice": item.get("firmware_choice","current")}

    def update_config(self, device_id, board, board_hash, ssid, wifi_password):
        with self.lock:
            item = self.devices.get(device_id)
            if not isinstance(item,dict) or not item.get("configured"):
                raise ValueError("Select a configured RFLink device")
            if not isinstance(ssid,str) or not 1 <= len(ssid.encode("utf-8")) <= 32:
                raise ValueError("Invalid Wi-Fi SSID")
            if not wifi_password:
                if ssid != item["wifi_ssid"]:
                    raise ValueError("Enter a new Wi-Fi password when changing networks")
                wifi_password = item["wifi_password"]
            if not isinstance(wifi_password,str) or not 8 <= len(wifi_password) <= 63:
                raise ValueError("Wi-Fi password must be 8-63 characters")
            installed = bool(item.get("provisioned") or item.get("physical_id"))
            if board.get("board_id") != item.get("board_id"):
                raise ValueError("Board identity cannot be changed")
            if installed:
                if (board_hash != item.get("board_hash") or ssid != item.get("wifi_ssid")
                        or wifi_password != item.get("wifi_password")):
                    item["provisioning_pending"] = True
                item["build_board_hash"] = board_hash
            else:
                item["board_hash"] = board_hash
                item.pop("build_board_hash", None)
            item.update(board=board, wifi_ssid=ssid,wifi_password=wifi_password,
                        config_revision=secrets.token_hex(8))
            self._persist()
            return self.config_public(device_id)

    def select_firmware(self, device_id, firmware):
        """Switch the selected immutable source without modifying Wi-Fi/board or
        invalidating other version-specific verified build packages.
        """
        if firmware != "current" and not (
            isinstance(firmware, dict) and
            isinstance(firmware.get("tag"), str) and
            isinstance(firmware.get("sha"), str) and
            isinstance(firmware.get("release_id"), int) and
            not isinstance(firmware.get("release_id"), bool) and
            isinstance(firmware.get("repo"), str)
        ):
            raise ValueError("Select a verified published release or current development source")
        with self.lock:
            item=self.devices.get(device_id)
            if not isinstance(item,dict) or not item.get("configured"):
                raise ValueError("Choose a configured RFLink to change firmware versions")
            item["firmware_choice"]=firmware
            self._persist()
            return {"device_id":device_id,"firmware_choice":firmware}

    def link(self, config_id, discovered_id):
        # A user must explicitly confirm the device, never auto-match two
        # boards solely because their GPIO profile hashes are identical.
        with self.lock:
            configured = self.devices.get(config_id)
            target = self.devices.get(discovered_id)
            if not isinstance(configured,dict) or not configured.get("configured") or not configured.get("managed"):
                raise ValueError("Choose a saved RFLink configuration")
            if configured.get("physical_id"):
                raise ValueError("This configuration is already linked to a physical RFLink")
            if not isinstance(target,dict) or target.get("managed") or not target.get("online"):
                raise ValueError("Choose an online, unclaimed RFLink")
            if any(other is not configured and isinstance(other,dict) and
                   other.get("physical_id")==discovered_id
                   for other in self.devices.values()):
                raise ValueError("This physical RFLink is already linked to another configuration")
            if configured.get("board_id")!=target.get("board_id") or configured.get("board_hash")!=target.get("board_hash"):
                raise ValueError("Discovered RFLink hardware profile does not match this configuration")
            configured.update(ip=target["ip"],online=True,physical_id=discovered_id,
                              firmware=target["firmware"],provisioned=True,
                              identity_verified=target.get("identity_verified",False),
                              wifi_connected=target.get("wifi_connected",False),
                              discovery_hint="",
                              last_seen=target.get("last_seen",""))
            # Explicit legacy recovery supersedes any incomplete automatic
            # enrollment from a firmware that doesn't yet report an rf-MAC ID.
            for field in ("expected_physical_id","expected_firmware_version",
                          "expected_since","observed_firmware"):
                configured.pop(field,None)
            self.devices.pop(discovered_id,None)
            self._persist()
        return self.status()

    def generate_key(self):
        # 24 bytes from the OS CSPRNG; 192 bits of entropy.
        return {"key": secrets.token_urlsafe(24)}

    def mark_provisioned(self, device_id):
        with self.lock:
            if device_id in self.devices and self.devices[device_id].get("configured"):
                self.devices[device_id]["provisioned"] = True
                self._persist()

    def discover(self):
        with self.lock:
            if self.scanning:
                return self.status()
            self.scanning = True
            self.error = ""
        threading.Thread(target=self._scan, daemon=True, name="rflink-discovery").start()
        return self.status()

    def _scan(self):
        with self.lock:
            # Known local network, or two common domestic subnet defaults.
            # Set your own /24 once for other networks or VLANs.
            networks = [self.network] if self.network else ["192.168.178.0/24", "192.168.1.0/24"]
            # Pending USB devices may join an IoT VLAN different from the HA
            # default. Reuse a *known* matching board's last /24 only for
            # discovery. The physical ID (never the subnet/pinout) still
            # decides which saved configuration may be claimed.
            pending = [d for d in self.devices.values() if isinstance(d, dict)
                       and d.get("expected_physical_id")]
            hinted = set()
            for expected in pending:
                for candidate in self.devices.values():
                    if not isinstance(candidate, dict):
                        continue
                    ip = candidate.get("ip", "")
                    if (self._safe_ip(ip) and
                        candidate.get("board_id") == expected.get("board_id") and
                        candidate.get("board_hash") == expected.get("board_hash")):
                        hinted.add(str(ipaddress.IPv4Network(ip + "/24", strict=False)))
            # Avoid 4+ broad /24 scans by prioritizing specifically observed
            # IoT subnets while enrollment is pending; no new LAN-wide scan
            # happens at all outside a bounded pending/discovery operation.
            if pending and hinted and not self.network:
                networks = sorted(hinted)[:2]
            elif pending and hinted:
                networks += [cidr for cidr in sorted(hinted)[:2] if cidr not in networks]
            # A linked native RFLink's last-known IoT /24 matters more than
            # assuming it is still on one of Home Assistant's common LANs.
            # Never infer a trusted identity from its old IP: this only
            # decides which local addresses to probe.
            for entry in self.devices.values():
                if not isinstance(entry, dict) or not entry.get("managed"):
                    continue
                ident = entry.get("physical_id") or entry.get("expected_physical_id")
                if not isinstance(ident, str) or not HARDWARE_ID.fullmatch(ident):
                    continue
                ip = entry.get("ip", "")
                if self._safe_ip(ip):
                    cidr = str(ipaddress.IPv4Network(ip + "/24", strict=False))
                    if cidr not in networks:
                        networks.append(cidr)
            networks = networks[:3]  # Keep manual discovery bounded as well.
            ips = {ip for d in self.devices.values() if isinstance(d, dict)
                   for ip in [d.get("ip", "")] if self._safe_ip(ip)}
            for n in networks:
                ips.update(str(ip) for ip in ipaddress.IPv4Network(n).hosts())
            # A subnet scan can take seconds. Do not flash previously verified
            # devices offline before their known address has even been checked.
        found_ips = set()
        found_identities = {}
        physical_candidates = {}
        try:
            with ThreadPoolExecutor(max_workers=DISCOVERY_WORKERS) as pool:
                tasks = {pool.submit(probe, ip): ip for ip in sorted(ips)}
                for future in as_completed(tasks):
                    try:
                        result = future.result()
                    except (OSError, ValueError, json.JSONDecodeError):
                        continue
                    if not isinstance(result, dict) or result.get("ip") != tasks[future]:
                        continue
                    ip = result["ip"]
                    found_ips.add(ip)
                    ident = result.get("id")
                    found_identities[ip] = ident
                    if (isinstance(ident, str) and HARDWARE_ID.fullmatch(ident)
                            and result.get("identity_verified") is True):
                        # Delay physical-ID linking until all addresses are
                        # checked. Two IPs claiming the same ID are ambiguous.
                        candidates = physical_candidates.setdefault(ident, {})
                        if len(candidates) < 2:
                            candidates[ip] = result
                    else:
                        with self.lock:
                            self._store_found(result)
            with self.lock:
                for ident, candidates in physical_candidates.items():
                    if len(candidates) != 1:
                        for saved in self.devices.values():
                            if (isinstance(saved, dict) and saved.get("managed")
                                and (saved.get("physical_id") == ident or
                                     saved.get("expected_physical_id") == ident)):
                                saved["online"] = False
                                saved["discovery_hint"] = "duplicate_identity"
                        continue
                    self._store_found(next(iter(candidates.values())))
                # Only mark a known IP offline after the full scan actually
                # tried it. A different RFLink at the same IP is NOT online
                # evidence for the saved device.
                for saved in self.devices.values():
                    if not isinstance(saved, dict):
                        continue
                    ip = saved.get("ip", "")
                    if not self._safe_ip(ip):
                        continue
                    # A device answering at this address but presenting the
                    # wrong hardware ID must not keep the saved card online.
                    expected=saved.get("physical_id") or saved.get("id")
                    observed=found_identities.get(ip)
                    if ip not in found_ips or (ip in found_ips and
                            saved.get("managed") and observed != expected):
                        saved["online"] = False
                self._persist()
        except Exception:
            with self.lock:
                self.error = "Discovery failed; try a smaller LAN range or add an IP manually"
        finally:
            with self.lock:
                self.scanning = False
            if self._on_activity_finished:
                self._on_activity_finished()

    def _recovery_targets(self):
        """Frozen identity/profile requirements for offline saved devices.

        Discovery candidates are network addresses only; an address, device
        name, matching pinout or firmware version NEVER authorizes relinking.
        """
        candidates = {}
        for obj in self.devices.values():
            if not isinstance(obj, dict) or not obj.get("managed") or obj.get("online"):
                continue
            identity = obj.get("expected_physical_id") or obj.get("physical_id")
            if not isinstance(identity, str) or not HARDWARE_ID.fullmatch(identity):
                continue
            verified = obj.get("identity_verified") is True and (
                obj.get("physical_id") == identity)
            flashed = obj.get("expected_physical_id") == identity
            if (verified or flashed) and obj.get("board_id") and obj.get("board_hash"):
                candidates.setdefault(identity, []).append(
                    (obj["board_id"], obj["board_hash"]))
        # Old or manually edited inventory files may accidentally contain
        # duplicate hardware IDs. Never pick a preferred owner by dict order.
        return {identity: boards[0] for identity, boards in candidates.items()
                if len(boards) == 1}

    def recover_offline(self, *, force=False, device_id=None):
        """Launch one safe physical-ID search, with a bounded retry interval.

        The timer-driven path uses a five-minute cooldown. The authenticated
        manual Find action can bypass it once, but cannot flood subnets with
        repeated scans or specify arbitrary IP addresses.
        """
        with self.lock:
            if self.scanning or self.refreshing:
                return False
            targets = self._recovery_targets()
            if device_id is not None:
                saved = self.devices.get(device_id)
                if not isinstance(saved, dict) or not saved.get("managed"):
                    return False
                ident = saved.get("expected_physical_id") or saved.get("physical_id")
                if ident not in targets:
                    return False
                targets = {ident: targets[ident]}
            if not targets:
                return False
            now = time.monotonic()
            cooldown = 30 if force else RECOVERY_INTERVAL_SECONDS
            if self._last_recovery and now - self._last_recovery < cooldown:
                return False
            self._last_recovery = now
            self.recovering = True
            self.scanning = True
        threading.Thread(target=self._recover, args=(targets,), daemon=True,
                         name="rflink-identity-recovery").start()
        return True

    def _recover(self, requested=None):
        """DNS first; bounded last-known VLAN subnet scan only as fallback."""
        try:
            # Normal DNS is often enough after a DHCP change, but the host
            # name is only a locator. Validate actual /api/status before use.
            with self.lock:
                pending = dict(self._recovery_targets())
                suffix = self.dns_domain
                if requested is not None:
                    pending = {ident: profile for ident, profile in pending.items()
                               if requested.get(ident) == profile}
            for ident, (board, fingerprint) in pending.items():
                found = find_verified_dns(ident, board, fingerprint, suffix, probe)
                if not found:
                    continue
                with self.lock:
                    if self._recovery_targets().get(ident) == (board, fingerprint):
                        self._store_found(found)
                        self._persist()
            with self.lock:
                targets = self._recovery_targets()
                if requested is not None:
                    targets = {ident: profile for ident, profile in targets.items()
                               if requested.get(ident) == profile}
                if not targets:
                    return
                networks = []
                if self.network:
                    networks.append(self.network)
                # Prefer the RFLink's own last-known VLAN, even if the global
                # scan scope still points at a different Home Assistant LAN.
                for obj in self.devices.values():
                    if not isinstance(obj, dict):
                        continue
                    ident = obj.get("expected_physical_id") or obj.get("physical_id")
                    if ident not in targets:
                        continue
                    for address in (obj.get("ip", ""), obj.get("previous_ip", "")):
                        if self._safe_ip(address):
                            subnet = str(ipaddress.IPv4Network(address + "/24", strict=False))
                            if subnet not in networks:
                                networks.append(subnet)
                if not networks:
                    # A just-flashed ESP32 may not have a previous LAN IP.
                    # Use the same two conservative defaults as manual
                    # discovery; never search public or unbounded ranges.
                    networks = ["192.168.178.0/24", "192.168.1.0/24"]
                if len(networks) > RECOVERY_MAX_SUBNETS:
                    offset = self._recovery_cursor % len(networks)
                    networks = [networks[(offset + i) % len(networks)]
                                for i in range(RECOVERY_MAX_SUBNETS)]
                    self._recovery_cursor = offset + RECOVERY_MAX_SUBNETS
                ips = {str(ip) for network in networks
                       for ip in ipaddress.IPv4Network(network).hosts()}
                self._recovery_attempts += 1
            # Accumulate at most two distinct addresses per physical ID.
            # If multiple devices claim the same MAC, do NOT guess which one
            # owns the saved configuration or its OTA credentials.
            matches = {}
            with ThreadPoolExecutor(max_workers=DISCOVERY_WORKERS) as pool:
                futures = {pool.submit(probe, ip): ip for ip in sorted(ips)}
                for future in as_completed(futures):
                    try:
                        found = future.result()
                    except (OSError, ValueError, json.JSONDecodeError):
                        continue
                    if (not isinstance(found, dict) or
                            found.get("identity_verified") is not True or
                            found.get("id") not in targets or
                            found.get("ip") != futures[future]):
                        continue
                    bucket = matches.setdefault(found["id"], {})
                    if len(bucket) < 2:
                        bucket[found["ip"]] = found
            with self.lock:
                # Recheck identity ownership at commit time: the user may
                # remove or relink a device while the subnet scan runs.
                current = self._recovery_targets()
                for identity, hits in matches.items():
                    if identity not in current:
                        continue
                    if len(hits) != 1:
                        for saved in self.devices.values():
                            if isinstance(saved, dict) and saved.get("managed") and (
                                    saved.get("physical_id") == identity or
                                    saved.get("expected_physical_id") == identity):
                                saved["discovery_hint"] = "duplicate_identity"
                        continue
                    found = next(iter(hits.values()))
                    if current[identity] != (
                            found.get("board_id"), found.get("board_hash")):
                        continue
                    self._store_found(found)
                # The normal monitor must survive a Builder restart and
                # remember the newly verified IP, not retry its old address.
                self._persist()
        except Exception:
            with self.lock:
                self.error = "Identity recovery scan failed; check subnet routing and TCP/80"
        finally:
            with self.lock:
                self.recovering = False
                self.scanning = False
            if self._on_activity_finished:
                self._on_activity_finished()

    @staticmethod
    def _probe_cached_or_dns(ip, saved, suffix):
        """Resolve exact physical hostname only after saved-IP health fails."""
        try:
            result = probe(ip, timeout=2.5)
        except (OSError, ValueError, json.JSONDecodeError):
            result = None
        ident = saved.get("expected_physical_id") or saved.get("physical_id")
        profile_ok = (isinstance(result, dict) and
                      result.get("id") == ident and
                      result.get("board_id") == saved.get("board_id") and
                      result.get("board_hash") == saved.get("board_hash"))
        if profile_ok or saved.get("discovery_hint") == "duplicate_identity":
            return result
        if (isinstance(ident, str) and HARDWARE_ID.fullmatch(ident) and
                (saved.get("identity_verified") is True or
                 saved.get("expected_physical_id") == ident) and
                saved.get("board_id") and saved.get("board_hash")):
            found = find_verified_dns(
                ident, saved["board_id"], saved["board_hash"], suffix, probe)
            if found:
                return found
        return result

    def refresh_known(self):
        """Probe existing device IPs, then DNS if identity is not reachable."""
        with self.lock:
            if self.scanning or self.refreshing:
                return
            self.refreshing = True
        threading.Thread(target=self._refresh, daemon=True, name="rflink-device-health").start()

    def _refresh(self):
        try:
            with self.lock:
                known = [(device_id, dict(device), device.get("ip", ""))
                         for device_id, device in self.devices.items()
                         if isinstance(device, dict) and self._safe_ip(device.get("ip", ""))]
                suffix = self.dns_domain
            with ThreadPoolExecutor(max_workers=HEALTH_WORKERS) as pool:
                checks = {pool.submit(self._probe_cached_or_dns, ip, snapshot, suffix):
                          (device_id, ip) for device_id, snapshot, ip in known}
                for task in as_completed(checks):
                    device_id, ip = checks[task]
                    try:
                        result = task.result()
                    except (OSError, ValueError, json.JSONDecodeError):
                        result = None
                    with self.lock:
                        old = self.devices.get(device_id)
                        if not isinstance(old, dict) or old.get("ip") != ip:
                            continue
                        old["online"] = False
                        old["last_checked"] = datetime.now(timezone.utc).isoformat(timespec="seconds")
                        # A duplicated MAC claim must remain blocked until a
                        # subsequent full identity scan proves uniqueness.
                        if old.get("discovery_hint") == "duplicate_identity":
                            continue
                        old.pop("discovery_hint", None)
                        if (result and result["id"] in (
                                old.get("physical_id", device_id),
                                old.get("expected_physical_id")) and
                                result["board_id"] == old.get("board_id") and
                                result["board_hash"] == old.get("board_hash")):
                            self._store_found(result)
                        elif result:
                            # An HTTP response with the wrong identity is not
                            # proof this is the saved board: never transfer OTA
                            # credentials or silently relink by IP or pinout.
                            old["discovery_hint"] = (
                                "link_required" if old.get("configured") and
                                not old.get("physical_id") and
                                result.get("board_id") == old.get("board_id") and
                                result.get("board_hash") == old.get("board_hash")
                                else "identity_mismatch"
                            )
                
            with self.lock:
                self._persist()
        finally:
            with self.lock:
                self.refreshing = False
            if self._on_activity_finished:
                self._on_activity_finished()

    @staticmethod
    def _safe_ip(ip):
        try:
            local_ip(ip)
            return True
        except (ValueError, TypeError):
            return False

    def save_key(self, device_id, key):
        if not isinstance(key, str) or not 12 <= len(key) <= 64:
            raise ValueError("OTA key must be 12 to 64 characters")
        with self.lock:
            if device_id not in self.devices or not self.devices[device_id].get("managed"):
                raise ValueError("Adopt a RFLink before saving its password")
            if self.devices[device_id].get("configured") and self.devices[device_id].get("provisioned"):
                raise ValueError("Cannot change OTA password after first flash without changing it on the RFLink")
            self.devices[device_id]["key"] = key
            if self.devices[device_id].get("configured"):
                self.devices[device_id]["config_revision"] = secrets.token_hex(8)
            self._persist()
        return self.status()

    def get_key(self, device_id):
        with self.lock:
            obj = self.devices.get(device_id)
            if not isinstance(obj, dict) or not obj.get("key"):
                raise ValueError("No OTA password saved for the selected RFLink")
            return obj["key"]

    def get_wifi_password(self, device_id):
        return self.get_config(device_id).get("wifi_password", "")

    def is_configured(self, device_id):
        with self.lock:
            return bool(self.devices.get(device_id,{}).get("configured"))

    def delete_key(self, device_id):
        with self.lock:
            if device_id not in self.devices:
                raise ValueError("RFLink not found")
            self.devices[device_id].pop("key", None)
            self._persist()
        return self.status()

    def get_target(self, device_id):
        with self.lock:
            item = self.devices.get(device_id)
            if not isinstance(item, dict):
                raise ValueError("Select a recognized RFLink")
            ip, key = item.get("ip", ""), item.get("key", "")
            if not key:
                raise ValueError("Save this RFLink's OTA password in Settings")
            return local_ip(ip), key
