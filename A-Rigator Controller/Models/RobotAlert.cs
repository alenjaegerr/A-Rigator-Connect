namespace A_Rigator_Controller.Models;

public sealed class RobotAlert
{
    public string Category { get; init; } = string.Empty;
    public string Title { get; init; } = string.Empty;
    public string Message { get; init; } = string.Empty;
    public DateTimeOffset CreatedAt { get; init; } = DateTimeOffset.Now;

    public string Icon => Category switch
    {
        "battery-critical" => "🪫",
        "obstacle" => "⚠️",
        "water-low" => "💧",
        _ => "ℹ️"
    };

    public string TimestampLabel => CreatedAt.ToLocalTime().ToString("MMM d · h:mm tt");

    public int NotificationId => Category switch
    {
        "battery-critical" => 6101,
        "obstacle" => 6102,
        "water-low" => 6103,
        _ => 6199
    };
}
