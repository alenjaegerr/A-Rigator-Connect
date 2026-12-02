using A_Rigator_Controller.Models;

namespace A_Rigator_Controller.Services;

public interface IRobotAlertNotificationService
{
    void Notify(RobotAlert alert);
}

/// <summary>
/// Posts robot alerts to the Android notification shade. The in-app history
/// is maintained by DashboardViewModel and remains available on every platform.
/// </summary>
public sealed class RobotAlertNotificationService : IRobotAlertNotificationService
{
#if ANDROID
    private const string ChannelId = "arigator_robot_alerts";
    private const string ChannelName = "A-Rigator alerts";
#endif

    public void Notify(RobotAlert alert)
    {
#if ANDROID
        try
        {
            var context = Microsoft.Maui.ApplicationModel.Platform.AppContext;
            if (OperatingSystem.IsAndroidVersionAtLeast(33) &&
                AndroidX.Core.Content.ContextCompat.CheckSelfPermission(
                    context, Android.Manifest.Permission.PostNotifications) !=
                Android.Content.PM.Permission.Granted)
                return;

            if (OperatingSystem.IsAndroidVersionAtLeast(26))
            {
                var manager = (Android.App.NotificationManager?)context.GetSystemService(
                    Android.Content.Context.NotificationService);
                manager?.CreateNotificationChannel(new Android.App.NotificationChannel(
                    ChannelId, ChannelName, Android.App.NotificationImportance.High)
                {
                    Description = "Battery, obstacle and water-tank alerts from A-Rigator."
                });
            }

            var notification = new AndroidX.Core.App.NotificationCompat.Builder(context, ChannelId)
                .SetSmallIcon(Android.Resource.Drawable.IcDialogInfo)
                .SetContentTitle(alert.Title)
                .SetContentText(alert.Message)
                .SetStyle(new AndroidX.Core.App.NotificationCompat.BigTextStyle().BigText(alert.Message))
                .SetPriority(AndroidX.Core.App.NotificationCompat.PriorityHigh)
                .SetAutoCancel(true)
                .Build();

            AndroidX.Core.App.NotificationManagerCompat.From(context)
                .Notify(alert.NotificationId, notification);
        }
        catch (Exception ex)
        {
            System.Diagnostics.Debug.WriteLine($"[RobotAlerts] Android notification failed: {ex}");
        }
#endif
    }
}
