//! Vehicles from data: archetypes (`object-physical-vehicle-*` PropertySets), handling tuning
//! (`Vehicles-*Properties`), spawn sets (`default-vehiclespawnset-*`) and paint looks
//! (`StateBlock.<Paint>_VehicleLook`). Read from the `sddump props` text dump (cache/props.txt),
//! which prints every set with its own values plus schema defaults, and its parents.
//!
//! Facts [N, cache/props.txt 2026-11-22]:
//! * archetype `object-physical-vehicle-625MHC01` (parent `-CommonCar`):
//!   component_StreamedResource.ResourceList = [Data\Vehicles_New\625MHC01,
//!   Data\Vehicles_New\WheelStyle13] (body file, wheel file), TextureSetList =
//!   [Data\Vehicles_New\625MHC01_ts001]; component_CarPhysicsMover.physicsPropertySetHuman = Vehicles-625MHC01Properties,
//!   physicsPropertySetAI = Vehicles-AI_625MHCProperties, boundingBoxMin/Max (-2.3,-0.8,0) /
//!   (2.25,0.8,1.4); ChaseCameraParameters = Cameras-ChaseCameraCommon; VehicleLook = 9 paint
//!   names (GoldPaint, SilverPaint, ...); component_CharacterAnimation.RigName = 625MHC01.
//! * file uid = hash32_upper("<ResourceList entry>.perm.bin"), archive Vehicles
//!   (Data\Vehicles_New\625MHC01.perm.bin = E2B54E93: rig 625MHC01, models
//!   625MHC01_MT00_BODY_A/B/C (LODs) + _MT01_ (small, morph/damage data [I]), materials,
//!   collision bundle, parkour containers; WheelStyle13 = F6C11CC5: WHEELSTYLE13_A/B/C).
//! * handling set Vehicles-625MHC01Properties (parents Vehicles-GenericCarProperties <-
//!   -BaseVehicleProperties <- -BasePhysicsProperties): mass 1600, engine_maxTorque 230,
//!   engine_min/opt/maxRPM 600/5500/7000, torqueFactorAtMin/MaxRPM 0.7/1.0, gear ratios
//!   6/4/2.8/1.9/1.5, finalDrive 4.5, reverse 5, up/downshiftRPM 6500/4000, highSpeedGovernor 130,
//!   reverseSpeedGovernor 70, steering_maxAngle 40, SensitivityLo/Hi 1.0/0.3 between
//!   SensitivityMin/MaxSpeed 20/85, SteeringModelExponent 1.5, wheels_frictionFront/Rear
//!   1.65/1.55, wheels_radius 0.36, brakes_maxTorqueFront/Rear 1000/1300, aero drag coefficient
//!   4.0, frontal area 1.0, air density 1.3, suspension spring rate 25/30, rest length
//!   0.485/0.457, other_chassisUnitInertiaYaw 1.5, other_extraGravity -5.
//! * Units are not in data: speeds (governors, steering speeds) read as km/h, angles as degrees
//!   [I]. How the engine uses each field (Havok vehicle kit) is [I]; see `crate` users.
//! * Paint: materials bind sbVehicleLook = StateBlock.DefaultPaint_VehicleLook (resource uid
//!   13346281); an archetype's VehicleLook names select StateBlock.<Name>_VehicleLook, whose
//!   schema uid (@0x74) = hash32_upper of that full name [N: GoldPaint -> A4AA317F]; exe string
//!   "StateBlock.%s_VehicleLook" [N]. Value 0 (float4) = paint colour [I meaning].

use std::collections::HashMap;

/// One PropertySet of the text dump: parents + flattened values by path ("a/b/c").
#[derive(Debug, Clone, Default)]
pub struct PropSection {
    pub name: String,
    pub parents: Vec<String>,
    pub values: HashMap<String, String>,
    pub lists: HashMap<String, Vec<String>>,
}

/// Index over cache/props.txt (`=== short (full) [...] parents [a, b] schema X` headers).
pub struct PropsText {
    txt: String,
    index: HashMap<String, (usize, usize)>,
}

/// "Float(1.5)" -> "1.5", "Str(\"x\")" -> "x", "Floats([a, b])" -> "a, b", trailing
/// "  [schema, bit N]" removed.
fn clean_value(v: &str) -> String {
    let v = v.split("  [schema").next().unwrap_or(v).trim();
    let inner = match (v.find('('), v.ends_with(')')) {
        (Some(i), true) if v[..i].chars().all(|c| c.is_ascii_alphanumeric()) && i > 0 => &v[i + 1..v.len() - 1],
        _ => v,
    };
    let inner = inner.trim_start_matches('[').trim_end_matches(']');
    inner.trim_matches('"').to_string()
}

impl PropsText {
    pub fn new(txt: String) -> PropsText {
        let mut index = HashMap::new();
        let mut starts: Vec<(usize, String)> = Vec::new();
        let mut pos = 0usize;
        for line in txt.split_inclusive('\n') {
            if let Some(h) = line.strip_prefix("=== ") {
                if let (Some(a), Some(b)) = (h.find(" ("), h.find(") [")) {
                    if a < b {
                        starts.push((pos, h[a + 2..b].to_string()));
                    }
                }
            }
            pos += line.len();
        }
        for (k, (s, name)) in starts.iter().enumerate() {
            let e = starts.get(k + 1).map_or(txt.len(), |x| x.0);
            index.entry(name.clone()).or_insert((*s, e));
        }
        PropsText { txt, index }
    }

    pub fn load(path: &str) -> Option<PropsText> {
        std::fs::read_to_string(path).ok().map(PropsText::new)
    }

    pub fn names(&self) -> impl Iterator<Item = &str> {
        self.index.keys().map(String::as_str)
    }

    pub fn section(&self, name: &str) -> Option<PropSection> {
        let (s, e) = *self.index.get(name)?;
        let body = &self.txt[s..e];
        let mut lines = body.lines();
        let head = lines.next()?;
        let parents = head
            .split_once("parents [")
            .and_then(|(_, r)| r.split_once(']'))
            .map(|(p, _)| p.split(", ").map(str::trim).filter(|x| !x.is_empty()).map(String::from).collect())
            .unwrap_or_default();
        let mut sec = PropSection { name: name.to_string(), parents, ..Default::default() };
        // path stack by depth (indent 2 = depth 0)
        let mut stack: Vec<String> = Vec::new();
        for l in lines {
            let indent = l.len() - l.trim_start().len();
            if indent < 2 {
                continue;
            }
            let depth = indent / 2 - 1;
            let t = l.trim();
            stack.truncate(depth);
            if let Some(rest) = t.strip_prefix('[') {
                // list item "[i] value" of the key one level up
                let Some((idx, val)) = rest.split_once("] ") else { continue };
                let parent = stack.join("/");
                sec.lists.entry(parent).or_default().push(clean_value(val));
                while stack.len() < depth {
                    stack.push(String::new());
                }
                stack.push(idx.to_string());
                continue;
            }
            let Some((key, rest)) = t.split_once(" : ") else { continue };
            while stack.len() < depth {
                stack.push(String::new());
            }
            stack.push(key.to_string());
            if let Some((_, v)) = rest.split_once(" = ") {
                sec.values.insert(stack.join("/"), clean_value(v));
            }
        }
        Some(sec)
    }

    /// Value at `path` in `set` or (depth-first, in order) its parents.
    pub fn get(&self, set: &str, path: &str) -> Option<String> {
        self.get_depth(set, path, 0)
    }
    fn get_depth(&self, set: &str, path: &str, depth: u32) -> Option<String> {
        if depth > 12 {
            return None;
        }
        let s = self.section(set)?;
        if let Some(v) = s.values.get(path) {
            return Some(v.clone());
        }
        s.parents.iter().find_map(|p| self.get_depth(p, path, depth + 1))
    }
    /// Non-empty list at `path` in `set` or its parents.
    pub fn list(&self, set: &str, path: &str) -> Vec<String> {
        self.list_depth(set, path, 0)
    }
    fn list_depth(&self, set: &str, path: &str, depth: u32) -> Vec<String> {
        if depth > 12 {
            return vec![];
        }
        let Some(s) = self.section(set) else { return vec![] };
        if let Some(v) = s.lists.get(path).filter(|v| !v.is_empty()) {
            return v.clone();
        }
        for p in &s.parents {
            let v = self.list_depth(p, path, depth + 1);
            if !v.is_empty() {
                return v;
            }
        }
        vec![]
    }
    pub fn f(&self, set: &str, path: &str) -> Option<f32> {
        self.get(set, path)?.trim().parse().ok()
    }
}

/// Handling parameters (Vehicles-*Properties) [N values, I use].
#[derive(Debug, Clone)]
pub struct Tuning {
    pub set: String,
    pub mass: f32,
    pub num_wheels: u32,
    pub engine_max_torque: f32,
    pub engine_min_rpm: f32,
    pub engine_opt_rpm: f32,
    pub engine_max_rpm: f32,
    pub torque_factor_min_rpm: f32,
    pub torque_factor_max_rpm: f32,
    /// forward gear ratios (drivetrain_gearRatioTable if present, else gearRatio1..5)
    pub gears: Vec<f32>,
    pub final_drive: f32,
    pub reverse_ratio: f32,
    pub upshift_rpm: f32,
    pub downshift_rpm: f32,
    pub clutch_delay: f32,
    pub front_torque_ratio: f32,
    pub rear_torque_ratio: f32,
    /// km/h [I unit]
    pub high_speed_governor: f32,
    pub reverse_speed_governor: f32,
    pub drag_coefficient: f32,
    pub frontal_area: f32,
    pub air_density: f32,
    pub brake_torque_front: f32,
    pub brake_torque_rear: f32,
    /// degrees
    pub steer_max_angle: f32,
    pub steer_sens_lo: f32,
    pub steer_sens_hi: f32,
    pub steer_sens_min_speed: f32,
    pub steer_sens_max_speed: f32,
    pub steer_exponent: f32,
    pub steer_centering_rate: f32,
    pub friction_front: f32,
    pub friction_rear: f32,
    pub wheel_radius_front: f32,
    pub wheel_radius_rear: f32,
    pub spring_rate_front: f32,
    pub spring_rate_rear: f32,
    pub damping_compression_front: f32,
    pub damping_compression_rear: f32,
    pub inertia_yaw: f32,
    pub extra_gravity: f32,
    pub handbrake_rear_friction: f32,
    pub resistance_min: f32,
    pub resistance_max: f32,
    pub resistance_max_speed: f32,
    pub collision_restitution: f32,
    /// damping_normalSpinDamping (1/s [I unit])
    pub spin_damping: f32,
    /// suspension_*ShockDampingExtension (rebound; compression is `damping_compression_*`)
    pub damping_extension_front: f32,
    pub damping_extension_rear: f32,
    /// suspension_*UpTravelLimit / DownTravelLimit (m): bump travel above / droop below the
    /// rig wheel position [N values, I: the rig pose taken as the loaded rest position]
    pub up_travel_front: f32,
    pub up_travel_rear: f32,
    pub down_travel_front: f32,
    pub down_travel_rear: f32,
    /// other_chassisUnitInertiaPitch / Roll (inertia / mass, m^2 [I unit, Havok vehicle kit
    /// "unit inertia"])
    pub inertia_pitch: f32,
    pub inertia_roll: f32,
    /// other_torquePitchFactor / other_torqueRollFactor: share of the longitudinal / lateral
    /// load-transfer torque that reaches the body [N values, I use]
    pub torque_pitch_factor: f32,
    pub torque_roll_factor: f32,
}

impl Tuning {
    pub fn from_props(p: &PropsText, set: &str) -> Tuning {
        // fallbacks = Vehicles-GenericCarProperties as dumped on 2026-11-22
        let g = |k: &str, d: f32| p.f(set, k).unwrap_or(d);
        let table: Vec<f32> = p.list(set, "drivetrain_gearRatioTable").iter().filter_map(|v| v.parse::<f32>().ok()).filter(|r| *r > 0.0).collect();
        let gears = if table.is_empty() {
            (1..=5).map(|i| g(&format!("drivetrain_gearRatio{i}"), [6.0, 4.0, 2.8, 1.9, 1.5][i - 1])).filter(|r| *r > 0.0).collect()
        } else {
            table
        };
        Tuning {
            set: set.to_string(),
            mass: g("mass", 2000.0),
            num_wheels: g("numWheels", 4.0) as u32,
            engine_max_torque: g("engine_maxTorque", 235.0),
            engine_min_rpm: g("engine_minRPM", 600.0),
            engine_opt_rpm: g("engine_optRPM", 5500.0),
            engine_max_rpm: g("engine_maxRPM", 7000.0),
            torque_factor_min_rpm: g("engine_torqueFactorAtMinRPM", 0.0),
            torque_factor_max_rpm: g("engine_torqueFactorAtMaxRPM", 1.0),
            gears,
            final_drive: g("drivetrain_finalDriveRatio", 4.5),
            reverse_ratio: g("drivetrain_reverseGearRatio", 5.0),
            upshift_rpm: g("drivetrain_upshiftRPM", 6500.0),
            downshift_rpm: g("drivetrain_downshiftRPM", 4000.0),
            clutch_delay: g("drivetrain_clutchDelayTime", 0.0),
            front_torque_ratio: g("drivetrain_frontWheelTorqueRatio", 0.0),
            rear_torque_ratio: g("drivetrain_rearWheelTorqueRatio", 0.5),
            high_speed_governor: g("highSpeedGovernor", 130.0),
            reverse_speed_governor: g("reverseSpeedGovernor", 45.0),
            drag_coefficient: g("aerodynamics_dragCoefficient", 4.3),
            frontal_area: g("aerodynamics_frontalArea", 1.0),
            air_density: g("aerodynamics_airDensity", 1.5),
            brake_torque_front: g("brakes_maxTorqueFront", 1000.0),
            brake_torque_rear: g("brakes_maxTorqueRear", 1300.0),
            steer_max_angle: g("steering_maxAngle", 40.0),
            steer_sens_lo: g("steering_SensitivityLo", 1.0),
            steer_sens_hi: g("steering_SensitivityHi", 0.3),
            steer_sens_min_speed: g("steering_SensitivityMinSpeed", 20.0),
            steer_sens_max_speed: g("steering_SensitivityMaxSpeed", 75.0),
            steer_exponent: g("steering_SteeringModelExponent", 1.5),
            steer_centering_rate: g("steering_CenteringRate", 100.0),
            friction_front: g("wheels_frictionFront", 1.65),
            friction_rear: g("wheels_frictionRear", 1.55),
            wheel_radius_front: g("wheels_radius_front", 0.36),
            wheel_radius_rear: g("wheels_radius_rear", 0.36),
            spring_rate_front: g("suspension_frontSpringRate", 25.0),
            spring_rate_rear: g("suspension_rearSpringRate", 35.0),
            damping_compression_front: g("suspension_frontShockDampingCompression", 3.5),
            damping_compression_rear: g("suspension_rearShockDampingCompression", 3.5),
            inertia_yaw: g("other_chassisUnitInertiaYaw", 1.5),
            extra_gravity: g("other_extraGravity", -5.0),
            handbrake_rear_friction: g("burnout_SpinRearTireFrictionAtLowSpeed", 0.4),
            resistance_min: g("engine_resistanceMin", 0.33),
            resistance_max: g("engine_resistanceMax", 0.1),
            resistance_max_speed: g("engine_resistanceMaxSpeed", 60.0),
            collision_restitution: g("collision_restitution", 0.25),
            spin_damping: g("damping_normalSpinDamping", 3.0),
            damping_extension_front: g("suspension_frontShockDampingExtension", 6.0),
            damping_extension_rear: g("suspension_rearShockDampingExtension", 6.0),
            up_travel_front: g("suspension_frontUpTravelLimit", 0.1),
            up_travel_rear: g("suspension_rearUpTravelLimit", 0.1),
            down_travel_front: g("suspension_frontDownTravelLimit", 0.2),
            down_travel_rear: g("suspension_rearDownTravelLimit", 0.2),
            inertia_pitch: g("other_chassisUnitInertiaPitch", 0.5),
            inertia_roll: g("other_chassisUnitInertiaRoll", 1.0),
            torque_pitch_factor: g("other_torquePitchFactor", 0.85),
            torque_roll_factor: g("other_torqueRollFactor", 0.62),
        }
    }

    /// Engine torque factor at `rpm`: piecewise linear minRPM -> optRPM (1.0) -> maxRPM [I shape
    /// from the three authored points].
    pub fn torque_factor(&self, rpm: f32) -> f32 {
        let (a, o, b) = (self.engine_min_rpm, self.engine_opt_rpm.max(self.engine_min_rpm + 1.0), self.engine_max_rpm.max(self.engine_opt_rpm + 1.0));
        if rpm <= a {
            self.torque_factor_min_rpm
        } else if rpm <= o {
            self.torque_factor_min_rpm + (1.0 - self.torque_factor_min_rpm) * (rpm - a) / (o - a)
        } else if rpm <= b {
            1.0 + (self.torque_factor_max_rpm - 1.0) * (rpm - o) / (b - o)
        } else {
            0.0
        }
    }

    /// Steering sensitivity at `kmh`: Lo up to SensitivityMinSpeed, Hi from SensitivityMaxSpeed,
    /// blended with SteeringModelExponent in between [I curve].
    pub fn steer_sensitivity(&self, kmh: f32) -> f32 {
        let span = (self.steer_sens_max_speed - self.steer_sens_min_speed).max(1.0);
        let t = ((kmh.abs() - self.steer_sens_min_speed) / span).clamp(0.0, 1.0).powf(self.steer_exponent.max(0.1));
        self.steer_sens_lo + (self.steer_sens_hi - self.steer_sens_lo) * t
    }
}

/// A vehicle archetype (object-physical-vehicle-*) resolved through its parents.
#[derive(Debug, Clone)]
pub struct Archetype {
    pub name: String,
    pub model_name: String,
    /// Data\Vehicles_New\... entries in load order
    pub resources: Vec<String>,
    /// component_StreamedResource.TextureSetList entries (Data\Vehicles_New\<Name>_ts00N)
    pub texture_set_list: Vec<String>,
    pub physics_human: String,
    pub physics_ai: String,
    pub chase_camera: String,
    pub paints: Vec<String>,
    pub bbox_min: [f32; 3],
    pub bbox_max: [f32; 3],
    pub vehicle_type: String,
    pub description: String,
    /// IsTaxiProperty [N]: taxi archetypes (625MHCTaxi01 and children) share the private car's
    /// body file, whose TAXI* meshes only belong on taxis [I]
    pub is_taxi: bool,
    /// VehiclePriorityClassList (e.g. AverageDriver, TaxiDriver, TransitDriver, TruckDriver,
    /// VanDriver) [N]: the driver class a character must hold to drive it (see
    /// [`character_driver_classes`]; rule [I])
    pub driver_classes: Vec<String>,
}

/// Driver classes a character archetype holds [N lists]: the union over the archetype and all
/// its parents of VehicleDriverTypeList (object-physical-character-drivers-* sets),
/// DriverTypeList and schema_classlist/ClassTypeList (e.g. AverageDriver, TaxiDriver,
/// NoTruckDriver). A character may drive a vehicle whose VehiclePriorityClassList names one of
/// its classes [I rule: matches the CommonCar AverageDriver / NoAverageDriver pairing].
pub fn character_driver_classes(p: &PropsText, set: &str) -> Vec<String> {
    let mut out: Vec<String> = Vec::new();
    let mut stack: Vec<(String, u32)> = vec![(set.to_string(), 0)];
    let mut seen: std::collections::HashSet<String> = std::collections::HashSet::new();
    while let Some((n, d)) = stack.pop() {
        if d > 12 || !seen.insert(n.clone()) {
            continue;
        }
        let Some(s) = p.section(&n) else { continue };
        for k in ["VehicleDriverTypeList", "DriverTypeList", "schema_classlist/ClassTypeList"] {
            for c in s.lists.get(k).into_iter().flatten() {
                if !out.contains(c) {
                    out.push(c.clone());
                }
            }
        }
        for par in &s.parents {
            stack.push((par.clone(), d + 1));
        }
    }
    out
}

fn floats3(v: Option<String>, d: [f32; 3]) -> [f32; 3] {
    let Some(v) = v else { return d };
    let f: Vec<f32> = v.split(',').filter_map(|x| x.trim().parse().ok()).collect();
    if f.len() == 3 { [f[0], f[1], f[2]] } else { d }
}

impl Archetype {
    pub fn from_props(p: &PropsText, set: &str) -> Option<Archetype> {
        let resources: Vec<String> = p.list(set, "component_StreamedResource/ResourceList").into_iter().filter(|r| r.starts_with("Data\\")).collect();
        if resources.is_empty() {
            return None;
        }
        let mover = |k: &str| p.get(set, &format!("component_CarPhysicsMover/{k}")).or_else(|| p.get(set, &format!("component_PhysicsMover/{k}")));
        Some(Archetype {
            name: set.to_string(),
            model_name: mover("modelName").unwrap_or_default(),
            resources,
            texture_set_list: p.list(set, "component_StreamedResource/TextureSetList").into_iter().filter(|r| r.starts_with("Data\\")).collect(),
            physics_human: mover("physicsPropertySetHuman").unwrap_or_else(|| "Vehicles-GenericCarProperties".into()),
            physics_ai: mover("physicsPropertySetAI").unwrap_or_default(),
            chase_camera: p.get(set, "ChaseCameraParameters").unwrap_or_else(|| "Cameras-ChaseCameraCommon".into()),
            paints: p.list(set, "VehicleLook"),
            bbox_min: floats3(mover("boundingBoxMin"), [-2.3, -0.9, 0.0]),
            bbox_max: floats3(mover("boundingBoxMax"), [2.3, 0.9, 1.5]),
            vehicle_type: p.get(set, "component_VehicleProperties/simObjectVehicleType").unwrap_or_default(),
            description: p.get(set, "Description").unwrap_or_default(),
            is_taxi: p.get(set, "IsTaxiProperty").is_some_and(|v| v.to_ascii_lowercase().contains("true")),
            driver_classes: p.list(set, "VehiclePriorityClassList"),
        })
    }

    /// Resolve by short name: "625MHC01", "object-physical-vehicle-625MHC01", or a model name.
    pub fn find(p: &PropsText, name: &str) -> Option<Archetype> {
        let full = if name.starts_with("object-physical-vehicle-") { name.to_string() } else { format!("object-physical-vehicle-{name}") };
        let hit = p
            .names()
            .find(|n| n.eq_ignore_ascii_case(&full))
            .map(String::from)
            .or_else(|| p.names().find(|n| n.starts_with("object-physical-vehicle-") && n.to_ascii_lowercase().contains(&name.to_ascii_lowercase())).map(String::from))?;
        Archetype::from_props(p, &hit)
    }

    /// Body file path (first resource that is neither a wheel style nor a texture set).
    pub fn body_path(&self) -> Option<&str> {
        self.resources.iter().map(String::as_str).find(|r| !is_wheel(r) && !is_texture_set(r))
    }
    /// (front wheel path, rear wheel path) - rear falls back to front.
    pub fn wheel_paths(&self) -> (Option<&str>, Option<&str>) {
        let w: Vec<&str> = self.resources.iter().map(String::as_str).filter(|r| is_wheel(r) && !is_texture_set(r)).collect();
        let front = w.iter().copied().find(|r| !r.to_ascii_lowercase().ends_with("_rear"));
        let rear = w.iter().copied().find(|r| r.to_ascii_lowercase().ends_with("_rear")).or(front);
        (front, rear)
    }
    /// Extra part files after the body (e.g. 625MHCTaxi01: `625MHC01_TaxiLight`,
    /// `Accessories01`) [N ResourceList]. Their models are authored in the car's model space
    /// (TaxiLight vertex bounds x -0.30..0, y +-0.20, z up to 1.58 = on the 625MHC01 roof,
    /// bbox max z 1.4) [N bounds, I rule for the other parts].
    pub fn part_paths(&self) -> Vec<&str> {
        let body = self.body_path();
        self.resources.iter().map(String::as_str).filter(|r| Some(*r) != body && !is_wheel(r) && !is_texture_set(r)).collect()
    }
    pub fn texture_sets(&self) -> Vec<&str> {
        self.texture_set_list.iter().map(String::as_str).chain(self.resources.iter().map(String::as_str).filter(|r| is_texture_set(r))).collect()
    }
}

fn is_wheel(r: &str) -> bool {
    r.to_ascii_lowercase().contains("\\wheelstyle")
}
fn is_texture_set(r: &str) -> bool {
    let l = r.to_ascii_lowercase();
    l.contains("_ts0") || l.contains("_ts_")
}

/// File uid of a resource path (`<path>.perm.bin`, archive Vehicles) [N].
pub fn perm_uid(path: &str) -> u32 {
    crate::hash::hash32_upper(&format!("{path}.perm.bin"))
}

/// One material slot of a vehicle bound to a Global placeholder texture (DEFAULTDIFFUSEnn).
#[derive(Debug, Clone)]
pub struct PlaceholderSlot {
    /// material resource name ("625MHC01|11|TAXIDECAL01.625mhc01")
    pub material: String,
    /// true for texDiffuse2 (the decal layer, UV1), false for texDiffuse
    pub second: bool,
    pub placeholder: u32,
}

fn name_tokens(n: &str) -> Vec<String> {
    n.to_ascii_uppercase()
        .split(['_', '|', '.', '~'])
        .map(|t| t.trim_end_matches(|c: char| c.is_ascii_digit()).to_string())
        .filter(|t| t.len() >= 4)
        .collect()
}

/// Vehicle texture sets: which set texture fills each placeholder slot.
///
/// Facts [N, 2026-11-22]: vehicle body files hold no textures; every 625MHC01 material binds
/// real texture names or the Global B04A4C10 placeholders - paint V_PAINT01 texDiffuse =
/// DEFAULTDIFFUSE01, TAXIDECAL01 texDiffuse2 = DEFAULTDIFFUSE02, TAXIMASSIVE01 texDiffuse2 =
/// DEFAULTDIFFUSE03. The texture set files (`<Car>_ts001`) hold the real textures:
/// 625MHC01_ts001 = GLASS01_E/D, MISC01_S/D/N + V_DECAL_BLANK01_D2; 625MHCTaxi001_ts001 = the
/// same + V_TAXIDECAL01_D2, V_MASSIVE_TAXIAD01_D2, V_625MHCTAXI01_PAINT01_D. Like the
/// character sets (texset.rs) they carry no slot table.
///
/// Pairing rule [I]: texDiffuse2 placeholders take `_D2` textures, texDiffuse ones `_D`; only
/// set textures that no material binds by name compete; score = name tokens of the candidate
/// (>= 4 letters, digits stripped) found inside the material names (+3 for PAINT on a paint
/// slot `paint_material`); a zero score is accepted only for a texDiffuse slot with a single
/// candidate. Result on the two 625MHC sets: 01 -> PAINT01_D (taxi only), 02 -> TAXIDECAL01_D2
/// (taxi) / DECAL_BLANK01_D2 (private), 03 -> MASSIVE_TAXIAD01_D2 (taxi) / unpaired (private).
pub fn pair_placeholders(
    slots: &[PlaceholderSlot],
    paint_material: &dyn Fn(&str) -> bool,
    set: &[(String, u32)],
    referenced: &std::collections::HashSet<u32>,
) -> HashMap<u32, u32> {
    let mut by_ph: Vec<(u32, bool, Vec<&PlaceholderSlot>)> = Vec::new();
    for s in slots {
        match by_ph.iter_mut().find(|g| g.0 == s.placeholder && g.1 == s.second) {
            Some(g) => g.2.push(s),
            None => by_ph.push((s.placeholder, s.second, vec![s])),
        }
    }
    let mut out = HashMap::new();
    let mut used = std::collections::HashSet::new();
    for (ph, second, group) in by_ph {
        let suffix = if second { "_D2" } else { "_D" };
        let cands: Vec<&(String, u32)> = set.iter().filter(|(n, u)| n.to_ascii_uppercase().ends_with(suffix) && !referenced.contains(u)).collect();
        let mut best: Option<(i32, u32)> = None;
        for (n, u) in &cands {
            let toks = name_tokens(n);
            let mut s = 0i32;
            for g in &group {
                let m = g.material.to_ascii_uppercase();
                s += toks.iter().filter(|t| m.contains(t.as_str())).count() as i32;
                if !second && paint_material(&g.material) && n.to_ascii_uppercase().contains("PAINT") {
                    s += 3;
                }
            }
            if used.contains(u) {
                s -= 1;
            }
            if best.is_none_or(|b| s > b.0) {
                best = Some((s, *u));
            }
        }
        if let Some((s, u)) = best {
            if s > 0 || (!second && cands.len() == 1) {
                used.insert(u);
                out.insert(ph, u);
            }
        }
    }
    out
}

/// SpawnSet members of a `default-vehiclespawnset-*` set.
pub fn spawn_set(p: &PropsText, name: &str) -> Vec<String> {
    let full = if name.starts_with("default-vehiclespawnset-") { name.to_string() } else { format!("default-vehiclespawnset-{name}") };
    p.list(&full, "SpawnSet")
}

/// Schema uid of the paint state block `StateBlock.<name>_VehicleLook` [N].
pub fn paint_schema_uid(name: &str) -> u32 {
    crate::hash::hash32_upper(&format!("StateBlock.{name}_VehicleLook"))
}

/// The sbVehicleLook state block bound by a material chunk (Illusion::Material params @0x80 x
/// 0x38: name uid, type uid, ..., handle target uid @+0x28; count @0x70) [N layout, material.rs].
pub fn material_vehicle_look(c: &crate::chunk::Chunk) -> Option<u32> {
    if c.uid != crate::material::CHUNK_MATERIAL {
        return None;
    }
    let p = c.data();
    let rd = |o: usize| p.get(o..o + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap()));
    let n = rd(0x70)? as usize;
    let (h, hu) = (crate::hash::hash32("sbVehicleLook"), crate::hash::hash32_upper("sbVehicleLook"));
    (0..n.min(64)).find_map(|i| {
        let b = 0x80 + i * 0x38;
        let nu = rd(b)?;
        (nu == h || nu == hu).then(|| rd(b + 0x28)).flatten()
    })
}
