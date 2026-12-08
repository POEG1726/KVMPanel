// Port of pc-telemetry bclk_auto.c / bclk_auto.h: automatic BCLK target selection.

namespace KVMPanel.Host.Core.Bclk;

public struct BclkAutoConfig
{
    public uint Base, Middle, High;
    public uint LoadMiddle, LoadHigh, Hysteresis;
    public uint Temperature, Power, DwellSeconds;
}

public struct BclkReadings
{
    public double Load, Temperature, Power;
    public ulong SampledMs;
}

public static class BclkAuto
{
    public const ulong FreshMs = 6000, PollMs = 5000;

    /// <summary>Ensure all three presets fit the enabled frequency range.</summary>
    public static bool Valid(in BclkAutoConfig config, in SitPolicy policy) =>
        config.Base >= policy.Low && config.Base <= config.Middle &&
        config.Middle <= config.High && config.High <= policy.High &&
        config.LoadMiddle > config.Hysteresis &&
        config.LoadMiddle < config.LoadHigh && config.LoadHigh <= 100 &&
        config.Temperature >= 5 && config.Temperature <= 115 &&
        config.Power >= 5 && config.Power <= 500 &&
        config.DwellSeconds >= 1 && config.DwellSeconds <= 3600;

    /// <summary>Check freshness and protection limits. A latched trip uses the lower release thresholds.</summary>
    public static bool Protected(in BclkAutoConfig config, BclkReadings readings, ulong now, bool latched) =>
        readings.SampledMs == 0 || now - readings.SampledMs > FreshMs ||
        !double.IsFinite(readings.Load) || !double.IsFinite(readings.Temperature) || !double.IsFinite(readings.Power) ||
        readings.Temperature >= (double)config.Temperature - (latched ? 3 : 0) ||
        readings.Power >= (double)config.Power - (latched ? 5 : 0);

    /// <summary>Return an absolute target in hundredths of MHz, or zero when holding the current rate.</summary>
    public static uint Target(in BclkAutoConfig config, BclkReadings readings, bool isProtected,
                              uint current, ulong elapsedMs)
    {
        if (isProtected)
            return current == config.Base ? 0 : config.Base;
        if (elapsedMs < config.DwellSeconds * 1000UL)
            return 0;
        uint middleOn = config.LoadMiddle, highOn = config.LoadHigh;
        uint middleOff = middleOn - config.Hysteresis;
        uint highOff = highOn - config.Hysteresis;
        uint target = config.Base;
        if (readings.Load >= highOn || (current >= config.High && readings.Load >= highOff))
            target = config.High;
        else if (readings.Load >= middleOn || (current >= config.Middle && readings.Load >= middleOff))
            target = config.Middle;
        return current == target ? 0 : target;
    }
}
