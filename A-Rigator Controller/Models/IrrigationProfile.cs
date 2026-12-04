namespace A_Rigator_Controller.Models;

public sealed class IrrigationProfile
{
    public string Id { get; set; } = Guid.NewGuid().ToString("N");
    public string Name { get; set; } = "New profile";
    public string DirectionMode { get; set; } = "BothSides";
    public int DurationSeconds { get; set; } = 3;
    public int LeftDurationSeconds { get; set; } = 3;
    public int BackDurationSeconds { get; set; } = 3;
    public int RightDurationSeconds { get; set; } = 3;
    public int RepeatCount { get; set; } = 1;
    public DateTimeOffset UpdatedAt { get; set; } = DateTimeOffset.MinValue;

    public void ApplyDirectionMode()
    {
        // Map profiles from older app versions to the new fixed left/right model.
        if (DirectionMode is "FullSweep" or "BackSweep")
            DirectionMode = "BothSides";

        LeftDurationSeconds = DirectionMode is "LeftSweep" or "BothSides" ? DurationSeconds : 0;
        BackDurationSeconds = 0;
        RightDurationSeconds = DirectionMode is "RightSweep" or "BothSides" ? DurationSeconds : 0;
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
        RepeatCount = RepeatCount,
        UpdatedAt = DateTimeOffset.UtcNow
    };
}
