"""Offline universal RX v2 model and legacy adapter (phase A).

No hardware, no active replay/decoder changes. Full captures are private.
Legacy identity is an event-derived identity, scoped to one device; it is
not proof of physical frame or transmission identity.
"""
from __future__ import annotations

import hashlib
import json
import math
from pathlib import Path

if __package__:
    from .rf_replay import _parse_capture
else:
    from rf_replay import _parse_capture

SCHEMA_PATH = Path(__file__).resolve().parents[1] / "schemas" / "rx_capture_v2.json"
SCHEMA = json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))
VALUE_STATES = frozenset(("measured", "estimated", "reported", "derived"))


def empty_capture():
    """Every field exists on every radio; no unsupported defaults."""
    out = {"schema": SCHEMA["properties"]["schema"]["const"]}
    for group, spec in SCHEMA["properties"].items():
        if group == "schema":
            continue
        out[group] = {
            name: {"value": None, "unit": field["properties"]["unit"]["const"],
                   "state": "not_recorded", "method": None,
                   "reason": "legacy_source_did_not_record_value"}
            for name, field in spec["properties"].items()
        }
    return out


def _finite(value):
    return type(value) is int or (type(value) is float and math.isfinite(value))


def _valid(value, spec):
    if "anyOf" in spec:
        return any(_valid(value, sub) for sub in spec["anyOf"])
    t = spec.get("type")
    if t == "integer":
        return type(value) is int
    if t == "number":
        return _finite(value)
    if t == "string":
        return isinstance(value, str) and bool(value.strip())
    if t == "boolean":
        return type(value) is bool
    if t == "object":
        return isinstance(value, dict)
    if t == "array":
        return isinstance(value, list) and all(_valid(x, spec["items"]) for x in value) if "items" in spec else isinstance(value, list)
    if t == "null":
        return value is None
    return False


def set_field(out, group, name, value=None, *, state="reported", method=None, reason=None):
    """Fail closed on invalid fields, rather than inventing a measurement."""
    spec = SCHEMA["properties"][group]["properties"][name]["properties"]
    if state not in spec["state"]["enum"]:
        raise ValueError("unknown measurement state")
    if state in VALUE_STATES:
        if value is None or not _valid(value, spec["value"]):
            raise ValueError("invalid value for " + group + "." + name)
        if not isinstance(method, str) or not method.strip():
            raise ValueError("value requires provenance")
    elif value is not None or not isinstance(reason, str) or not reason.strip():
        raise ValueError("unavailable value requires null and reason")
    out[group][name] = dict(value=value, unit=spec["unit"]["const"],
                           state=state, method=method, reason=reason)


def _uint(value):
    if type(value) is int:
        return value if 0 <= value <= 2**64-1 else None
    if isinstance(value, str) and value.isascii() and value.isdecimal() and len(value) <= 20:
        n = int(value)
        return n if n <= 2**64-1 else None
    return None


def _token(value):
    if type(value) is int and value >= 0:
        return str(value)
    if isinstance(value, str) and 0 < len(value.strip()) <= 128:
        return value.strip()
    return None


def _reported(out, group, name, value, method="legacy_export_field", state="reported"):
    if value is not None:
        set_field(out, group, name, value, method=method, state=state)


def _identity(out, radio, boot, seq, phase, scope):
    boot, scope = _token(boot), _token(scope)
    seq = _uint(seq)
    _reported(out, "identity", "radio_id", radio)
    _reported(out, "identity", "boot_id", boot)
    _reported(out, "identity", "event_sequence", seq)
    _reported(out, "identity", "device_scope", scope)
    if boot is not None and seq is not None and seq > 0 and radio is not None:
        # Legacy event IDs may distinguish different capture views, not physical
        # transmissions. Device scope is separate and must match for comparisons.
        token = json.dumps([boot, radio, seq, phase], separators=(",", ":"))
        ident = "legacy-event-v1:" + hashlib.sha256(token.encode()).hexdigest()
        _reported(out, "identity", "capture_id", ident, "legacy_event_identity", "derived")
    else:
        set_field(out, "identity", "capture_id", state="unavailable",
                  reason="legacy_boot_radio_or_event_sequence_missing")


def normalize_legacy_capture(obj, meta=None, *, device_scope=None):
    """Normalize a legacy retained RF detail using its actual source fields.

    Use original JSON and CSV row metadata, not already default-filled replay
    records. The old parser validates supported legacy payloads. Its inferred
    frequency and ID are intentionally not copied. No automatic live integration.
    """
    cap = _parse_capture(obj, meta)
    source = obj["capture"] if obj.get("schema") == "rflink-rf-capture-v1" else obj
    meta = meta or {}
    out = empty_capture()
    phase = _token(cap["capture_phase"]) or "unknown"
    _identity(out, cap["radio"], cap["boot_id"], cap["sequence"], phase, device_scope)
    # New retained records explicitly identify the event namespace. Verify
    # every identity component against the row/envelope; never accept an
    # arbitrary imported ID or reinterpret historical decoder sequence IDs.
    boot_number = _uint(cap["boot_id"])
    seq = _uint(cap["sequence"])
    retained_phase = (cap["format"] == "signed_pulses_us" and phase == "pre_filter_rmt"
                      or cap["format"] == "fifo_stream_hex" and phase == "fifo868_stream_window")
    expected = (f"retained-v1:{boot_number}:{cap['radio']}:{seq}"
                if boot_number and boot_number <= 2**32-1 and seq and retained_phase else None)
    if (expected is not None and source.get("capture_id") == expected
            and _uint(source.get("capture_sequence")) == seq
            and _uint(source.get("event_sequence")) == seq
            and _uint(source.get("boot_id")) == boot_number):
        _reported(out, "identity", "capture_id", expected, "retained_event_identity_v1", "derived")
        _reported(out, "identity", "capture_sequence", seq, "retained_event_sequence", "derived")
    if "frequency_hz" in source:
        _reported(out, "rf", "frequency_hz", cap["frequency_hz"])
    configured = _uint(source.get("configured_frequency_hz"))
    if (configured and configured <= 2**32-1 and "frequency_hz" in source
            and abs(configured-cap["frequency_hz"]) <= 200000
            and retained_phase):
        _reported(out, "rf", "frequency_hz", configured, "retained_configured_receive_profile")
    fmt = cap["format"]
    pulses = fmt == "signed_pulses_us"
    clocked = fmt in ("clocked_bits_hex", "carrier_bits_hex")
    kind = "signed_pulses_us" if pulses else "demodulated_bits" if clocked else "fifo_bytes"
    data = cap["pulses_us"] if pulses else cap["hex"]
    for key, value in (("evidence_kind", kind), ("original_format", fmt),
                       ("capture_phase", phase if phase != "unknown" else None),
                       ("data", data), ("count", cap["count"]),
                       ("count_unit", "pulses" if pulses else "bytes")):
        _reported(out, "raw", key, value, "validated_legacy_payload")
    if clocked:
        _reported(out, "raw", "bit_count", cap["bit_count"])
        _reported(out, "raw", "bit_order", "msb_first", "legacy_clocked_format")
    if fmt == "fifo_stream_hex":
        _reported(out, "raw", "bit_count", cap["count"]*8, "stored_byte_count_times_eight", "derived")
        _reported(out, "identity", "rx_epoch", cap["stream_epoch"])
        for key, value in (("source_offset", cap["stream_offset"]),
                           ("trigger_offset", cap["trigger_offset"]),
                           ("source_offset_unit", "bytes"), ("trigger_offset_unit", "bytes")):
            _reported(out, "raw", key, value)
        _reported(out, "integrity", "capture_state",
                  "incomplete" if cap["incomplete"] else "complete_window")
        _reported(out, "time", "time_basis", "consumer_uptime")
    # Hash exact normalized evidence, not the old approximate pulse hash.
    payload = (json.dumps(data, separators=(",", ":")).encode() if pulses else bytes.fromhex(data))
    _reported(out, "raw", "payload_hash", hashlib.sha256(payload).hexdigest(),
              "normalized_payload", "derived")
    _reported(out, "raw", "hash_algorithm", "sha256_json_signed_integers" if pulses else "sha256_bytes",
              "normalized_payload", "derived")
    if pulses:
        _reported(out, "observation", "timing_stats", {"sum_abs_us": sum(map(abs, data))},
                  "sum_signed_durations", "derived")
        # Do not call this on-air duration: synthetic idle may be included.
    uptime = _uint(cap.get("uptime_ms"))
    if uptime is not None and uptime <= (2**64-1)//1000:
        _reported(out, "time", "observed_at_us", uptime*1000,
                  "legacy_log_uptime_ms_scaled", "derived")
    # New pre-filter RMT details have completion-local provenance. Never
    # substitute the current radio epoch for an older retained capture.
    if pulses and source.get("time_basis") == "rmt_completion_callback":
        epoch = _uint(source.get("rx_epoch"))
        observed = _uint(source.get("observed_at_us"))
        if epoch is not None and epoch <= 2**32-1 and observed is not None:
            _reported(out, "identity", "rx_epoch", epoch, "rmt_completion_metadata")
            callback = _uint(source.get("callback_sequence"))
            if callback is not None and callback <= 2**32-1:
                _reported(out, "identity", "callback_sequence", callback, "rmt_completion_metadata")
            _reported(out, "time", "observed_at_us", observed, "rmt_completion_callback")
            _reported(out, "time", "time_basis", "rmt_completion_callback")
    if fmt == "fifo_stream_hex" and source.get("time_basis") == "consumer_uptime":
        observed = _uint(source.get("observed_at_us"))
        if observed is not None and configured and configured <= 2**32-1:
            _reported(out, "time", "observed_at_us", observed, "consumer_monotonic_clock")
            _reported(out, "time", "time_basis", "consumer_uptime")
    utc_ms = _uint(cap.get("timestamp_utc_ms"))
    _reported(out, "time", "utc_timestamp_ms", utc_ms)
    utc = _token(cap.get("event_utc"))
    _reported(out, "time", "utc_timestamp", utc)
    # Packet quality is a reported legacy snapshot, not an associated sample
    # series. No synthetic min/max, mean, count or calibration.
    quality = cap.get("quality", {})
    if fmt == "fifo_bytes_hex":
        rssi = quality.get("rssi_dbm")
        if _finite(rssi) and -200 <= rssi <= 50:
            _reported(out, "quality", "rssi_last_dbm", rssi, "legacy_packet_quality_snapshot")
        lqi = quality.get("lqi")
        if type(lqi) is int and 0 <= lqi <= 127:
            _reported(out, "quality", "lqi", lqi, "legacy_packet_quality_snapshot")
        offset = quality.get("frequency_offset_hz")
        if _finite(offset) and -1000000 <= offset <= 1000000:
            _reported(out, "quality", "frequency_offset_hz", offset, "legacy_packet_quality_snapshot")
    context = cap.get("carrier_context", {})
    if clocked and type(context.get("samples")) is int and context["samples"] > 0:
        lo, hi = context.get("min_rssi_dbm_x2"), context.get("max_rssi_dbm_x2")
        if type(lo) is int and type(hi) is int and -400 <= lo <= hi <= 100:
            for key, value in (("rssi_min_dbm", lo/2), ("rssi_max_dbm", hi/2),
                               ("rssi_sample_count", context["samples"])):
                _reported(out, "quality", key, value, "legacy_estimated_carrier_context", "estimated")
        for key, old in (("carrier_sample_count", "samples"), ("carrier_high_count", "carrier_samples"),
                         ("first_sample_us", "first_sample_us"), ("last_sample_us", "last_sample_us"),
                         ("rssi_missed_samples", "missed_samples")):
            v = _uint(context.get(old))
            if key == "carrier_high_count" and v is not None and v > context["samples"]:
                continue
            _reported(out, "quality", key, v, "legacy_estimated_carrier_context", "estimated")
    _reported(out, "retention", "raw_state", "retained", "validated_legacy_payload")
    return out


def normalize_missing_legacy_event(row, *, device_scope=None):
    """Preserve event metadata even if original RF detail cannot be recovered.

    Caller must identify an RF event, not an arbitrary System/Web record.
    Ambiguous reasons stay ambiguous; an eviction is not reception loss.
    """
    out = empty_capture()
    radio = _uint(row.get("radio"))
    if radio is not None and radio > 255:
        radio = None
    _identity(out, radio, row.get("boot_id"), row.get("sequence"), "unknown", device_scope)
    # No capture ID from a missing detail: phase/physical linkage not known.
    set_field(out, "identity", "capture_id", state="unavailable",
              reason="legacy_detail_and_capture_phase_unavailable")
    reason = _token(row.get("detail_state"))
    if reason in ("not_retained_or_overwritten", "no_detail_or_overwritten",
                  "no_capture_link", "detail_snapshot_unavailable", "invalid_detail_length",
                  "invalid_detail_format"):
        _reported(out, "retention", "reason", reason)
    state = "invalid" if reason in ("invalid_detail_length", "invalid_detail_format") else "unavailable"
    _reported(out, "retention", "raw_state", state)
    set_field(out, "raw", "data", state="unavailable", reason="legacy_rf_detail_unavailable")
    return out
