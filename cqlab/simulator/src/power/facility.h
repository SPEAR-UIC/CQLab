#pragma once

// FacilityMeter — turns the machine's IT power over time into facility power,
// cost and carbon (FacilityConfig), integrating exactly: IT power and every
// signal are step functions, so each stretch between two changes is one term.
//
// It writes facility.csv, one row per `sample_seconds` bin holding the bin's
// averages, so the file stays small however many jobs the run has.

#include <fstream>
#include <functional>
#include <string>

#include "../core/system_model.h"

struct FacilityPower {
    double loss    = 0.0;   // power conversion
    double cooling = 0.0;
    double other   = 0.0;
    double total(double it_watts) const { return it_watts + loss + cooling + other; }
};

// Facility overhead at one instant. `facility` may be null (static pue only).
FacilityPower facility_power(const FacilityConfig* facility, double static_pue, double it_watts,
                             double max_it_watts, double temperature_c);

// Conversion efficiency at a load fraction: linear between the curve's points,
// flat beyond its ends; 1 for an empty curve.
double conversion_efficiency(const FacilityConfig& facility, double load);

struct FacilitySummary {
    bool   modelled             = false;   // a facility block was given
    double energy_kwh           = 0.0;     // facility
    double loss_energy_kwh      = 0.0;
    double cooling_energy_kwh   = 0.0;
    double other_energy_kwh     = 0.0;
    double cost                 = 0.0;
    double co2_kg               = 0.0;
    double peak_kw              = 0.0;     // facility
    double over_cap_seconds     = 0.0;     // time IT power was above the cap in force
};

class FacilityMeter {
public:
    FacilityMeter(const PowerConfig& power, double max_it_watts);

    void open(const std::string& facility_csv);

    // IT power was `it_watts` from `from` to `to`.
    void add(SimTime from, SimTime to, double it_watts);
    void finish();

    // Called for every stretch over which IT power and all signals are constant.
    using PieceFn = std::function<void(SimTime from, SimTime to, double it_watts, const FacilityPower&)>;
    void on_piece(PieceFn fn) { on_piece_ = std::move(fn); }
    // Report the pieces of a stretch to on_piece without counting it in the totals.
    void scan(SimTime from, SimTime to, double it_watts) const;

    FacilitySummary summary() const;

private:
    struct Bin {
        double seconds = 0, it = 0, loss = 0, cooling = 0, other = 0;
        double temperature = 0, price = 0, carbon = 0, cost = 0, co2_g = 0;
        double cap = 0, cap_seconds = 0;   // over the time a cap below the machine's maximum was in force
    };
    void    piece(SimTime from, SimTime to, double it_watts);
    void    write_bin();
    SimTime next_signal_change(SimTime t) const;

    PowerConfig    power_;
    FacilityConfig config_;       // the block given, or the static defaults
    bool           modelled_ = false;
    double         max_it_watts_;

    bool    started_   = false;
    SimTime bin_start_ = 0;
    Bin     bin_;
    Bin     total_;
    double  peak_watts_       = 0.0;
    double  over_cap_seconds_ = 0.0;
    std::ofstream file_;
    PieceFn on_piece_;
};
