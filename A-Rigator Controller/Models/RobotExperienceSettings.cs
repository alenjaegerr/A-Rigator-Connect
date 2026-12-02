namespace A_Rigator_Controller.Models;

public sealed class RobotExperienceSettings
{
    public int MusicTrack { get; set; }
    public string LedEffect { get; set; } = "Off";
    public DateTimeOffset UpdatedAt { get; set; } = DateTimeOffset.MinValue;

    public RobotExperienceSettings Copy() => new()
    {
        MusicTrack = Math.Clamp(MusicTrack, 0, 10),
        LedEffect = NormalizeLedEffect(LedEffect),
        UpdatedAt = UpdatedAt
    };

    public static string NormalizeLedEffect(string? effect) =>
        effect?.Trim().ToLowerInvariant() switch
        {
            "solid" => "Solid",
            "pulse" => "Pulse",
            "flash" => "Flash",
            _ => "Off"
        };
}
