//! The cop system's heat tunables (`default-copsystem-heatmeter_tunables`, parent
//! `default-encounters-defaults`, in cache/props.txt) [N values]. MODLOG 2026-11-22 "police".
//!
//! [N] exe (sdhdship.exe, Ghidra on the CopSystem vtable 0x14177bd78):
//! * commit of a heat event (vfunc +0x318, FUN_1403ecb90, debug string "Last committed
//!   HeatEvent(%d - %s) - Base(%.2f) X (%.2f) X (%.2f) = (%.2f)"): heat = min(cap, heat + base x
//!   density x buff) with base = `stimulus_<event>`, buff = 1.0 (0.5 with the heat-reduction
//!   perk), density (vfunc +0x3B8, FUN_1403ecab0) = `multiplier_density_one_to_five` /
//!   `_six_to_twelve` / `_thirdteen_up` by the count of live stimuli of the event's kind (1-5 /
//!   6-12 / 13+), times (1 - clothing heat reduction); cap = the threshold of the max level.
//!   Pending events are committed 0.5 s after they arrive (FUN_1403f0730), once each.
//! * level = number of `threshold_level1..5` the heat reaches (FUN_1403f1350); a rise from 0
//!   fires "Begin_Pursuit", a drop to 0 "End_Pursuit".
//! * escape (FUN_1403f1710): after the level's minimum pursuit time (table 0x14177add8: 0, 10,
//!   20, 30, 40, 60 s for levels 0..5), outside every heat region for the wave's timer, the heat
//!   is set to threshold(0) = 0.
//! * event order = eHEATEVENT_* (0x17409c0..): NONE, INTIMIDATION, ASSAULT_MELEE_PEDESTRIAN,
//!   ASSAULT_MELEE_COP, ASSAULT_WEAPON_PEDESTRIAN, ASSAULT_WEAPON_COP, MANSLAUGHTER_PEDESTRIAN,
//!   MANSLAUGHTER_COP, GANG_FIGHT, WAVE_WEAPON, FIRE_WEAPON, WRECKLESS_DRIVING,
//!   ASSAULT_VEHICLE_PEDESTRIAN, ASSAULT_VEHICLE_COP, MANSLAUGHTER_VEHICLE_PEDESTRIAN,
//!   MANSLAUGHTER_VEHICLE_COP, VEHICLE_HIJACK, GRAPPLE_OTHER, GRAPPLE_COP,
//!   VEHICLE_COLLISION_OTHER, VEHICLE_COLLISION_COP, VEHICLE_TIRE_HIT_OTHER,
//!   VEHICLE_TIRE_HIT_COP, KIDNAP, EXPLOSION, RESIST_ARREST.

use crate::vehicle::PropsText;

pub const TUNABLES: &str = "default-copsystem-heatmeter_tunables";

/// Minimum pursuit time per heat level before an escape can start (exe table 0x14177add8,
/// milliseconds 0 / 10000 / 20000 / 30000 / 40000 / 60000) [N].
pub const MIN_PURSUIT_S: [f32; 6] = [0.0, 10.0, 20.0, 30.0, 40.0, 60.0];

/// Heat event kinds in eHEATEVENT order (NONE left out) with their tunable names [N].
pub const EVENTS: [(&str, &str); 25] = [
    ("INTIMIDATION", "stimulus_intimidation"),
    ("ASSAULT_MELEE_PEDESTRIAN", "stimulus_assault_melee_pedestrian"),
    ("ASSAULT_MELEE_COP", "stimulus_assault_melee_cop"),
    ("ASSAULT_WEAPON_PEDESTRIAN", "stimulus_assault_weapon_pedestrian"),
    ("ASSAULT_WEAPON_COP", "stimulus_assault_weapon_cop"),
    ("MANSLAUGHTER_PEDESTRIAN", "stimulus_manslaughter_pedestrian"),
    ("MANSLAUGHTER_COP", "stimulus_manslaughter_cop"),
    ("GANG_FIGHT", "stimulus_gang_fight"),
    ("WAVE_WEAPON", "stimulus_wave_weapon"),
    ("FIRE_WEAPON", "stimulus_fire_weapon"),
    ("WRECKLESS_DRIVING", "stimulus_wreckless_driving"),
    ("ASSAULT_VEHICLE_PEDESTRIAN", "stimulus_assault_vehicle_pedestrian"),
    ("ASSAULT_VEHICLE_COP", "stimulus_assault_vehicle_cop"),
    ("MANSLAUGHTER_VEHICLE_PEDESTRIAN", "stimulus_manslaughter_vehicle_pedestrian"),
    ("MANSLAUGHTER_VEHICLE_COP", "stimulus_manslaughter_vehicle_cop"),
    ("VEHICLE_HIJACK", "stimulus_vehicle_hijack"),
    ("GRAPPLE_OTHER", "stimulus_grapple_other"),
    ("GRAPPLE_COP", "stimulus_grapple_cop"),
    ("VEHICLE_COLLISION_OTHER", "stimulus_vehicle_collision_other"),
    ("VEHICLE_COLLISION_COP", "stimulus_vehicle_collision_cop"),
    ("VEHICLE_TIRE_HIT_OTHER", "stimulus_vehicle_tire_hit_other"),
    ("VEHICLE_TIRE_HIT_COP", "stimulus_vehicle_tire_hit_cop"),
    ("KIDNAP", "stimulus_kidnap"),
    ("EXPLOSION", "stimulus_explosion"),
    ("RESIST_ARREST", "stimulus_resist_arrest"),
];

/// One spawn group of a wave: vehicle archetype + character archetype (+ passengers, weapon).
#[derive(Debug, Clone, Default)]
pub struct SpawnGroup {
    pub vehicle: String,
    pub character: String,
    pub passengers: u32,
    pub weapon: Option<String>,
}

/// A heat level's wave (`wave_definitions[i]`, named heat_level_<n>_land / _water) [N].
#[derive(Debug, Clone, Default)]
pub struct Wave {
    pub name: String,
    pub groups: Vec<SpawnGroup>,
    pub vehicle_population: u32,
    pub onfoot_population: u32,
    pub heatwave_timer: f32,
    pub cooldown_timer: f32,
    pub heat_radius_onfoot: f32,
    pub heat_radius_vehicle: f32,
    pub heat_radius_static: f32,
    pub ambient_density_onfoot: f32,
    pub ambient_density_invehicle: f32,
    pub roadblock_frequency: f32,
    pub enable_forward_spawning: bool,
}

#[derive(Debug, Clone, Default)]
pub struct HeatTunables {
    /// base heat per event, `EVENTS` order
    pub stimulus: Vec<f32>,
    /// threshold_level1..5
    pub thresholds: [f32; 5],
    /// density multipliers for 1-5 / 6-12 / 13+ live stimuli of a kind
    pub density: [f32; 3],
    pub within_view: f32,
    pub stimulus_alive: f32,
    pub last_event_timer: f32,
    pub arrest_distance: f32,
    pub arrest_closer_distance: f32,
    pub vehicle_spawn_min: f32,
    pub vehicle_spawn_max: f32,
    pub character_spawn_min: f32,
    pub character_spawn_max: f32,
    pub land: [Wave; 6],
}

fn wave(p: &PropsText, idx: usize) -> Wave {
    let base = format!("wave_definitions/{idx}");
    let f = |k: &str, d: f32| p.f(TUNABLES, &format!("{base}/{k}")).unwrap_or(d);
    let mut groups = Vec::new();
    for g in 0..4 {
        let gk = |k: &str| p.get(TUNABLES, &format!("{base}/spawn_groups/{g}/{k}"));
        let Some(ch) = gk("character") else { break };
        groups.push(SpawnGroup {
            vehicle: gk("vehicle").or_else(|| gk("boat")).unwrap_or_default(),
            character: ch,
            passengers: gk("num_passengers").and_then(|v| v.trim().parse().ok()).unwrap_or(0),
            weapon: gk("weapon"),
        });
    }
    Wave {
        name: p.list(TUNABLES, "wave_definitions").get(idx).map(|s| s.trim_start_matches("PropertySet ").to_string()).unwrap_or_default(),
        groups,
        vehicle_population: f("vehicle_population", 0.0) as u32,
        onfoot_population: f("onfoot_population", 0.0) as u32,
        heatwave_timer: f("heatwave_timer", 10.0),
        cooldown_timer: f("cooldown_timer", 5.0),
        heat_radius_onfoot: f("heat_radius_onfoot", 60.0),
        heat_radius_vehicle: f("heat_radius_vehicle", 150.0),
        heat_radius_static: f("heat_radius_static", 40.0),
        ambient_density_onfoot: f("ambient_density_onfoot", 1.0),
        ambient_density_invehicle: f("ambient_density_invehicle", 1.0),
        roadblock_frequency: f("roadblock_frequency", -1.0),
        enable_forward_spawning: p.get(TUNABLES, &format!("{base}/enable_forward_spawning")).is_some_and(|v| v.trim() == "true"),
    }
}

impl HeatTunables {
    /// Read from props (land waves = `heat_level_0..5` symbols -> their wave_definitions entry).
    pub fn from_props(p: &PropsText) -> Option<HeatTunables> {
        p.section(TUNABLES)?;
        let g = |k: &str, d: f32| p.f(TUNABLES, k).unwrap_or(d);
        let names: Vec<String> = p.list(TUNABLES, "wave_definitions").iter().map(|s| s.trim_start_matches("PropertySet ").to_string()).collect();
        let mut land: [Wave; 6] = Default::default();
        for (lv, w) in land.iter_mut().enumerate() {
            let want = p.get(TUNABLES, &format!("heat_level_{lv}")).unwrap_or_else(|| format!("heat_level_{lv}_land"));
            let idx = names.iter().position(|n| *n == want).unwrap_or(lv);
            *w = wave(p, idx);
        }
        Some(HeatTunables {
            stimulus: EVENTS.iter().map(|(_, k)| g(k, 0.0)).collect(),
            thresholds: [g("threshold_level1", 1000.0), g("threshold_level2", 2000.0), g("threshold_level3", 3000.0), g("threshold_level4", 4000.0), g("threshold_level5", 5000.0)],
            density: [g("multiplier_density_one_to_five", 1.0), g("multiplier_density_six_to_twelve", 1.25), g("multiplier_density_thirdteen_up", 1.5)],
            within_view: g("multiplier_within_view_of_police", 1.5),
            stimulus_alive: g("tunable_stimulus_alive_time", 5.0),
            last_event_timer: g("last_heat_event_timer", 3.0),
            arrest_distance: g("arrest_right_distance_threshold", 10.0),
            arrest_closer_distance: g("arrest_right_closer_distance_threshold", 3.0),
            vehicle_spawn_min: g("vehicle_generic_spawn_min_radius", 40.0),
            vehicle_spawn_max: g("vehicle_generic_spawn_max_radius", 210.0),
            character_spawn_min: g("character_generic_spawn_min_radius", 30.0),
            character_spawn_max: g("character_generic_spawn_max_radius", 50.0),
            land,
        })
    }

    /// Heat level (0..5) of a heat value.
    pub fn level(&self, heat: f32) -> u8 {
        self.thresholds.iter().filter(|t| heat >= **t).count() as u8
    }

    /// Density multiplier for `n` live stimuli of one kind.
    pub fn density_for(&self, n: usize) -> f32 {
        match n {
            0..=5 => self.density[0],
            6..=12 => self.density[1],
            _ => self.density[2],
        }
    }
}

/// `object-physical-weapon-firearm-<kind>-<name>` -> the weapon table id `<kind>_<name>`
/// (cache/weapons.tsv), e.g. pistol-9mm -> pistol_9mm, smg-45cal_taclight -> smg_45cal_taclight.
pub fn weapon_id(set: &str) -> Option<String> {
    let s = set.strip_prefix("object-physical-weapon-firearm-")?;
    Some(s.replacen('-', "_", 1))
}
