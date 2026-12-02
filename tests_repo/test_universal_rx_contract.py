"""Synthetic contract parity and legacy provenance; no private RF data."""
import copy
import json
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import rf_rx_model as model


def pulse(radio=0, seq=1, **kwargs):
    return dict(radio=radio, boot_id="12", sequence=seq,
                frequency_hz=433420000 if radio == 0 else 433920000,
                format="signed_pulses_us", capture_phase="pre_filter_rmt",
                uptime_ms=1234, pulses_us=[100,-200,300,-400], **kwargs)


def stream(**kwargs):
    return dict(radio=2, boot_id="12", sequence=2, frequency_hz=868300000,
                format="fifo_stream_hex", capture_phase="fifo868_stream_window",
                hex="A1 00 FF 01", stream_offset=100, trigger_offset=101,
                stream_epoch=4, incomplete=False, uptime_ms=1234, **kwargs)


def packet(**kwargs):
    return dict(radio=2, boot_id="12", sequence=3, frequency_hz=868300000,
                format="fifo_bytes_hex", hex="00"*63, **kwargs)


class UniversalRxContractTests(unittest.TestCase):
    def assert_shape(self, capture):
        self.assertEqual(set(capture), set(model.SCHEMA["required"]))
        for group, spec in model.SCHEMA["properties"].items():
            if group == "schema":
                self.assertEqual(capture[group], spec["const"])
                continue
            self.assertEqual(set(capture[group]), set(spec["required"]))
            for name, field in capture[group].items():
                props = spec["properties"][name]["properties"]
                self.assertEqual(set(field), set(props))
                self.assertEqual(field["unit"], props["unit"]["const"])
                self.assertIn(field["state"], props["state"]["enum"])
                if field["state"] in model.VALUE_STATES:
                    self.assertIsNotNone(field["value"])
                    self.assertTrue(model._valid(field["value"], props["value"]))
                    self.assertTrue(field["method"])
                else:
                    self.assertIsNone(field["value"])
                    self.assertTrue(field["reason"])

    def test_all_three_radios_same_keys_units_and_private_original_data(self):
        for source in (pulse(), pulse(1), stream(), packet()):
            capture = model.normalize_legacy_capture(source, device_scope="test")
            self.assert_shape(capture)
            expected = source.get("pulses_us", source.get("hex", "").replace(" ",""))
            self.assertEqual(capture["raw"]["data"]["value"], expected)
            self.assertIsNone(capture["quality"]["noise_floor_dbm"]["value"])
            self.assertIsNone(capture["quality"]["snr_estimate_db"]["value"])
            self.assertIsNone(capture["decode"]["protocol"]["value"])
            self.assertIsNone(capture["time"]["start_us"]["value"])
            self.assertIsNone(capture["time"]["duration_us"]["value"])
        a = model.normalize_legacy_capture(pulse())
        self.assertEqual(a["observation"]["timing_stats"]["value"]["sum_abs_us"], 1000)
        s = model.normalize_legacy_capture(stream())
        self.assertEqual(s["raw"]["bit_count"]["value"],32)
        self.assertEqual(s["identity"]["rx_epoch"]["value"],4)
        self.assertEqual(s["integrity"]["capture_state"]["value"],"complete_window")
        self.assertIsNone(s["integrity"]["frame_state"]["value"])

    def test_no_default_frequency_or_identity_from_missing_source(self):
        source = pulse()
        for key in ("frequency_hz","boot_id","sequence"):
            source.pop(key)
        c = model.normalize_legacy_capture(source)
        self.assertIsNone(c["rf"]["frequency_hz"]["value"])
        self.assertIsNone(c["identity"]["capture_id"]["value"])
        self.assertIsNone(c["identity"]["device_scope"]["value"])

    def test_stable_event_identity_not_payload_or_utc(self):
        a = pulse()
        b = dict(a, timestamp_utc_ms=123)
        c = dict(a, sequence=2)
        def identity(source):
            return model.normalize_legacy_capture(source)["identity"]["capture_id"]["value"]
        self.assertEqual(identity(a), identity(b))
        self.assertNotEqual(identity(a), identity(c))

    def test_rmt_completion_provenance(self):
        old = pulse()
        new = dict(old, rx_epoch=7, observed_at_us=1234567,
                   callback_sequence=42, time_basis="rmt_completion_callback")
        a = model.normalize_legacy_capture(old)
        b = model.normalize_legacy_capture(new)
        self.assertIsNone(a["identity"]["rx_epoch"]["value"])
        self.assertEqual(b["identity"]["rx_epoch"]["value"], 7)
        self.assertEqual(b["time"]["observed_at_us"]["value"], 1234567)
        self.assertEqual(b["time"]["time_basis"]["value"], "rmt_completion_callback")
        self.assertIsNone(b["time"]["start_us"]["value"])
        self.assertIsNone(b["time"]["end_us"]["value"])
        self.assertIsNone(b["time"]["duration_us"]["value"])
        self.assertEqual(a["raw"]["data"]["value"], b["raw"]["data"]["value"])
        self.assertEqual(a["identity"]["capture_id"]["value"], b["identity"]["capture_id"]["value"])
        malformed = model.normalize_legacy_capture(dict(new, rx_epoch=-1))
        self.assertIsNone(malformed["identity"]["rx_epoch"]["value"])

    def test_new_retained_identity_and_fifo_observation(self):
        for radio, original in enumerate((pulse(), pulse(1), stream())):
            seq = original["sequence"]
            identity = f"retained-v1:12:{radio}:{seq}"
            source = dict(original, capture_id=identity, capture_sequence=seq,
                          event_sequence=seq,
                          configured_frequency_hz=868299900 if radio == 2 else original["frequency_hz"],
                          observed_at_us=1234567,
                          time_basis="consumer_uptime" if radio == 2 else "rmt_completion_callback")
            if radio != 2:
                source.update(rx_epoch=7, callback_sequence=42)
            c = model.normalize_legacy_capture(source)
            self.assert_shape(c)
            self.assertEqual(c["identity"]["capture_id"]["value"], identity)
            self.assertEqual(c["identity"]["capture_sequence"]["value"], seq)
            self.assertEqual(c["time"]["observed_at_us"]["value"], 1234567)
            self.assertEqual(c["rf"]["frequency_hz"]["value"], source["configured_frequency_hz"])
            self.assertIsNone(c["time"]["start_us"]["value"])
            self.assertIsNone(c["time"]["duration_us"]["value"])
            self.assertIsNone(c["quality"]["rssi_last_dbm"]["value"])
            # Same event in standalone JSON and CSV with metadata.
            standalone = dict(source, seq=seq)
            standalone.pop("sequence")
            self.assertEqual(model.normalize_legacy_capture(standalone)["identity"]["capture_id"]["value"],identity)
            corrupt = model.normalize_legacy_capture(source, {"sequence":seq+10})
            self.assertNotEqual(corrupt["identity"]["capture_id"]["value"],identity)
            self.assertIsNone(corrupt["identity"]["capture_sequence"]["value"])
            old = model.normalize_legacy_capture(original)
            self.assertTrue(old["identity"]["capture_id"]["value"].startswith("legacy-event-v1:"))
            self.assertIsNone(old["identity"]["capture_sequence"]["value"])

    def test_quality_zero_and_missing_are_distinct(self):
        c = model.normalize_legacy_capture(packet(rssi_dbm=-74.5,lqi=0,frequency_offset_hz=0))
        q = c["quality"]
        self.assertEqual(q["rssi_last_dbm"]["value"],-74.5)
        self.assertEqual(q["lqi"]["value"],0)
        self.assertEqual(q["frequency_offset_hz"]["value"],0)
        self.assertIsNone(q["rssi_sample_count"]["value"])
        self.assertIsNone(q["rssi_max_dbm"]["value"])
        self.assertIsNone(q["hardware_crc_state"]["value"])
        bad = model.normalize_legacy_capture(packet(rssi_dbm=float("nan"), lqi=True,
                                                    frequency_offset_hz=10**1000))
        self.assertIsNone(bad["quality"]["rssi_last_dbm"]["value"])
        self.assertIsNone(bad["quality"]["lqi"]["value"])
        self.assertIsNone(bad["quality"]["frequency_offset_hz"]["value"])

    def test_historical_clocked_carrier_context(self):
        source = packet()
        source.update(format="carrier_bits_hex",hex="AABB",bit_count=16,
                      carrier_context=dict(samples=3,carrier_samples=2,
                         min_rssi_dbm_x2=-180,max_rssi_dbm_x2=-110,
                         first_sample_us=123,last_sample_us=456,missed_samples=0))
        c = model.normalize_legacy_capture(source)
        self.assert_shape(c)
        self.assertEqual(c["quality"]["rssi_min_dbm"]["value"],-90)
        self.assertEqual(c["quality"]["rssi_max_dbm"]["state"],"estimated")
        self.assertEqual(c["quality"]["rssi_missed_samples"]["value"],0)
        self.assertIsNone(c["quality"]["rssi_last_dbm"]["value"])

    def test_missing_raw_event_is_not_acquisition_loss(self):
        c = model.normalize_missing_legacy_event(dict(radio="2",boot_id="1",
            sequence="42",detail_state="no_detail_or_overwritten"))
        self.assert_shape(c)
        self.assertEqual(c["retention"]["reason"]["value"],"no_detail_or_overwritten")
        self.assertEqual(c["raw"]["data"]["state"],"unavailable")
        self.assertIsNone(c["integrity"]["dropped_units"]["value"])
        self.assertIsNone(c["identity"]["capture_id"]["value"])

    def test_invalid_states_and_measurement_types_rejected(self):
        c = model.empty_capture()
        with self.assertRaises(ValueError):
            model.set_field(c,"quality","rssi_last_dbm",True,method="test")
        with self.assertRaises(ValueError):
            model.set_field(c,"quality","rssi_last_dbm",0,state="not_measured",reason="test")
        with self.assertRaises(ValueError):
            model.set_field(c,"quality","rssi_last_dbm",0)
        with self.assertRaises(ValueError):
            model.set_field(c,"quality","rssi_last_dbm",state="not_measured")
        self.assert_shape(c)


if __name__ == "__main__":
    unittest.main()
