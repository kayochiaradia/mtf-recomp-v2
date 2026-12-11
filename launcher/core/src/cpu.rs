//! The processor's x86-64 level (the psABI's micro-architecture levels), counted as the runtime counts it
//! (`runtime/app/cpucheck.c`, `cpu_level`), so the launcher never starts a game that would refuse this processor.
//! doc: docs/dev/reference/launcher.md#the-processor

/// The environment variable that lowers the level for tests, read as `cpucheck.c` reads it (its first character, 1 to
/// 3, used only when lower): the launcher and the game it starts then agree.
pub const TEST_LEVEL_ENV: &str = "MTF_TEST_CPU_LEVEL";

/// The instruction-set features the levels are made of.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Features {
    pub sse3: bool,
    pub ssse3: bool,
    pub sse4_1: bool,
    pub sse4_2: bool,
    pub popcnt: bool,
    pub cmpxchg16b: bool,
    pub lahf_sahf: bool,
    /// AVX with its register state saved by the operating system (OSXSAVE, and XGETBV's XMM and YMM bits).
    pub avx: bool,
    pub avx2: bool,
    pub bmi1: bool,
    pub bmi2: bool,
    pub f16c: bool,
    pub fma: bool,
    pub lzcnt: bool,
    pub movbe: bool,
}

/// The level of a set of features: 1 (below v2), 2 (x86-64-v2: SSE4.2, POPCNT) or 3 (x86-64-v3: AVX2, FMA, BMI1/2).
pub fn level_of(f: &Features) -> u8 {
    let v2 = f.sse3 && f.ssse3 && f.sse4_1 && f.sse4_2 && f.popcnt && f.cmpxchg16b && f.lahf_sahf;
    let v3 = f.avx && f.avx2 && f.bmi1 && f.bmi2 && f.f16c && f.fma && f.lzcnt && f.movbe;
    match (v2, v3) {
        (false, _) => 1,
        (true, false) => 2,
        (true, true) => 3,
    }
}

/// This processor's features. std's detection gives AVX, AVX2, FMA and F16C only when CPUID says the processor has
/// XSAVE and OSXSAVE and XGETBV(0) has the XMM and YMM bits (6): the operating-system check `cpucheck.c` makes.
#[cfg(target_arch = "x86_64")]
pub fn features() -> Features {
    Features {
        sse3: std::arch::is_x86_feature_detected!("sse3"),
        ssse3: std::arch::is_x86_feature_detected!("ssse3"),
        sse4_1: std::arch::is_x86_feature_detected!("sse4.1"),
        sse4_2: std::arch::is_x86_feature_detected!("sse4.2"),
        popcnt: std::arch::is_x86_feature_detected!("popcnt"),
        cmpxchg16b: std::arch::is_x86_feature_detected!("cmpxchg16b"),
        lahf_sahf: lahf_sahf(),
        avx: std::arch::is_x86_feature_detected!("avx"),
        avx2: std::arch::is_x86_feature_detected!("avx2"),
        bmi1: std::arch::is_x86_feature_detected!("bmi1"),
        bmi2: std::arch::is_x86_feature_detected!("bmi2"),
        f16c: std::arch::is_x86_feature_detected!("f16c"),
        fma: std::arch::is_x86_feature_detected!("fma"),
        lzcnt: std::arch::is_x86_feature_detected!("lzcnt"),
        movbe: std::arch::is_x86_feature_detected!("movbe"),
    }
}

/// LAHF and SAHF in 64-bit mode: CPUID 0x8000_0001, ECX bit 0 (std's detection has no name for it).
#[cfg(target_arch = "x86_64")]
fn lahf_sahf() -> bool {
    let top = std::arch::x86_64::__cpuid(0x8000_0000).eax;
    top >= 0x8000_0001 && std::arch::x86_64::__cpuid(0x8000_0001).ecx & 1 == 1
}

/// This processor's level. Not an x86-64 processor: 3, as `cpucheck.c` says (the levels do not apply).
pub fn level() -> u8 {
    #[cfg(target_arch = "x86_64")]
    let level = level_of(&features());
    #[cfg(not(target_arch = "x86_64"))]
    let level = 3;
    level
}

/// The level the launcher goes by: `real`, lowered by the value of [`TEST_LEVEL_ENV`] when it is lower.
pub fn effective(real: u8, test: Option<&str>) -> u8 {
    match test.and_then(|t| t.bytes().next()) {
        Some(b @ b'1'..=b'3') if b - b'0' < real => b - b'0',
        _ => real,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn v2() -> Features {
        Features {
            sse3: true,
            ssse3: true,
            sse4_1: true,
            sse4_2: true,
            popcnt: true,
            cmpxchg16b: true,
            lahf_sahf: true,
            ..Features::default()
        }
    }

    fn v3() -> Features {
        Features {
            avx: true,
            avx2: true,
            bmi1: true,
            bmi2: true,
            f16c: true,
            fma: true,
            lzcnt: true,
            movbe: true,
            ..v2()
        }
    }

    #[test]
    fn the_levels_need_every_feature() {
        assert_eq!(level_of(&Features::default()), 1);
        assert_eq!(level_of(&v2()), 2);
        assert_eq!(level_of(&v3()), 3);
        // one missing feature drops a level
        assert_eq!(level_of(&Features { popcnt: false, ..v3() }), 1);
        assert_eq!(level_of(&Features { lahf_sahf: false, ..v2() }), 1);
        assert_eq!(level_of(&Features { avx: false, ..v3() }), 2); // AVX2 without the OS's YMM state
        assert_eq!(level_of(&Features { movbe: false, ..v3() }), 2);
    }

    #[test]
    fn the_test_variable_only_lowers() {
        assert_eq!(effective(3, None), 3);
        assert_eq!(effective(3, Some("2")), 2);
        assert_eq!(effective(3, Some("1")), 1);
        assert_eq!(effective(2, Some("3")), 2); // never raises
        assert_eq!(effective(3, Some("0")), 3); // out of range: ignored
        assert_eq!(effective(3, Some("")), 3);
        assert_eq!(effective(3, Some("2x")), 2); // the first character, as cpucheck.c reads it
    }

    #[test]
    fn this_processor_has_a_level() {
        assert!((1..=3).contains(&level()));
    }
}
