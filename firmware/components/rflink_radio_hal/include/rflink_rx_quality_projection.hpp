#pragma once
#include "rflink_rx_rssi.hpp"
#include "rflink_universal_rx.hpp"

namespace rflink::universal {
// Same field semantics in live staging and retained export. Samples are
// measured register values; their association and nominal dBm are estimates.
inline void project_rssi(RxQuality& q,const RssiEvidence& e){
  if(e.association==RssiAssociation::none)return;
  const Text method=e.association==RssiAssociation::rmt_estimated_interval?
    "cc1101_rssi_rmt_estimated_interval":"cc1101_rssi_fifo_service_coordinate";
  if(e.lookup_unavailable){
    q.rssi_sample_count.missing(State::unavailable,"sample_history_busy");
    q.rssi_missed_samples.missing(State::unavailable,"sample_history_busy");
    q.rssi_last_dbm.missing(State::unavailable,"sample_history_busy");
    q.rssi_min_dbm.missing(State::unavailable,"sample_history_busy");
    q.rssi_max_dbm.missing(State::unavailable,"sample_history_busy");
    q.rssi_mean_dbm.missing(State::unavailable,"sample_history_busy");
    return;
  }
  q.rssi_sample_count.set(e.count,State::reported,method);
  q.rssi_missed_samples.set(e.missed,State::reported,method);
  if(!e.count){
    q.rssi_last_dbm.missing(State::not_measured,"no_associated_sample");
    q.rssi_min_dbm.missing(State::not_measured,"no_associated_sample");
    q.rssi_max_dbm.missing(State::not_measured,"no_associated_sample");
    q.rssi_mean_dbm.missing(State::not_measured,"no_associated_sample");
    return;
  }
  q.rssi_last_dbm.set(e.last_x2/2.0,State::estimated,method,"nominal_uncalibrated_offset");
  q.rssi_min_dbm.set(e.min_x2/2.0,State::estimated,method,"nominal_uncalibrated_offset");
  q.rssi_max_dbm.set(e.max_x2/2.0,State::estimated,method,"nominal_uncalibrated_offset");
  q.rssi_mean_dbm.set(e.sum_x2/(2.0*e.count),State::estimated,method,"sample_arithmetic_mean_dbm");
  q.first_sample_us.set(e.first_us,State::reported,method);
  q.last_sample_us.set(e.last_us,State::reported,method);
  q.rssi_offset_db.set(74.0,State::reported,"nominal_cc1101_conversion");
  q.calibration_state.set("nominal_uncalibrated",State::reported,"cc1101_register_conversion");
}
}
