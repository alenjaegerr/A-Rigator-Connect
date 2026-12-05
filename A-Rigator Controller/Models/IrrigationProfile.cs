namespace A_Rigator_Controller.Models;

public sealed class IrrigationProfile
{
    public string Id { get; set; } = Guid.NewGuid().ToString("N");
    public string Name { get; set; } = "New profile";
    public string DirectionMode { get; set; } = "BothSides";
    public int DurationSeconds { get; set; } = 3;
    public int LeftDurationSeconds { get; set; } = 3;
    public int BackDurationSeconds { get; set; }
    public int RightDurationSeconds { get; set; } = 3;
    public int FullSweepDurationSeconds { get; set; } = 3;
    public int RepeatCount { get; set; } = 1;
    public DateTimeOffset UpdatedAt { get; set; } = DateTimeOffset.MinValue;

    public void ApplyDirectionMode()
    {
        if (DirectionMode == "BackSweep") DirectionMode = "FullSweep";
        if (DirectionMode == "FullSweep")
        {
            LeftDurationSeconds = 0;
            BackDurationSeconds = Math.Clamp(FullSweepDurationSeconds, 1, 60);
            RightDurationSeconds = 0;
            return;
        }

        BackDurationSeconds = 0;
        if (DirectionMode == "LeftSweep") RightDurationSeconds = 0;
        else if (DirectionMode == "RightSweep") LeftDurationSeconds = 0;
        else if (DirectionMode == "BothSides")
        {
            // Both Sides means both directions are enabled. Preserve independent
            // timers, but recover older profiles whose right duration was lost.
            LeftDurationSeconds = Math.Clamp(LeftDurationSeconds > 0 ? LeftDurationSeconds : DurationSeconds, 1, 60);
            RightDurationSeconds = Math.Clamp(RightDurationSeconds > 0 ? RightDurationSeconds : DurationSeconds, 1, 60);
        }
    }

    public IrrigationProfile Clone() => new()
    {
        Id = Guid.NewGuid().ToString("N"),
        Name = $"{Name} copy",
        DirectionMode = DirectionMode,
        DurationSeconds = DurationSeconds,
        LeftDurationSeconds = LeftDurationSeconds,
        BackDurationSeconds = BackDurationSeconds,
        RightDurationSeconds = RightDurationSeconds,
        FullSweepDurationSeconds = FullSweepDurationSeconds,
        RepeatCount = RepeatCount,
        UpdatedAt = DateTimeOffset.UtcNow
    };
}
