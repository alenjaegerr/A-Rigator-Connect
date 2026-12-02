using System.Net.Http.Headers;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using A_Rigator_Controller.Models;
using Microsoft.Maui.Storage;

namespace A_Rigator_Controller.Services;

/// <summary>
/// Local-first music/LED preferences with optional per-account Supabase backup.
/// Local persistence is always completed before attempting cloud synchronization.
/// </summary>
public sealed class RobotExperienceSettingsService : IRobotExperienceSettingsService
{
    private const string LocalKey = "arigator_robot_experience_settings_v1";
    private readonly HttpClient _http;
    private readonly ISupabaseConfigService _config;
    private readonly IAccountService _account;
    private readonly SemaphoreSlim _syncLock = new(1, 1);
    private static readonly JsonSerializerOptions JsonOptions = new(JsonSerializerDefaults.Web);

    public RobotExperienceSettingsService(
        HttpClient http,
        ISupabaseConfigService config,
        IAccountService account)
    {
        _http = http;
        _config = config;
        _account = account;
    }

    public RobotExperienceSettings LoadLocal()
    {
        try
        {
            var json = Preferences.Default.Get(LocalKey, string.Empty);
            if (!string.IsNullOrWhiteSpace(json))
            {
                var saved = JsonSerializer.Deserialize<RobotExperienceSettings>(json, JsonOptions);
                if (saved is not null)
                    return saved.Copy();
            }
        }
        catch (JsonException) { }

        return new RobotExperienceSettings();
    }

    public async Task<RobotExperienceSettings> LoadAsync(CancellationToken cancellationToken = default)
    {
        var local = LoadLocal();
        if (!CanSync) return local;

        await _syncLock.WaitAsync(cancellationToken);
        try
        {
            var url = BuildUrl($"?select=settings,updated_at&owner_id=eq.{Uri.EscapeDataString(_account.GoogleUserId!)}&limit=1");
            using var request = CreateRequest(HttpMethod.Get, url);
            using var response = await _http.SendAsync(request, cancellationToken);
            if (!response.IsSuccessStatusCode) return local;

            var body = await response.Content.ReadAsStringAsync(cancellationToken);
            var rows = JsonSerializer.Deserialize<List<CloudRow>>(body, JsonOptions) ?? new();
            var row = rows.FirstOrDefault();
            if (row?.Settings is null)
            {
                if (local.UpdatedAt > DateTimeOffset.MinValue)
                    await UploadAsync(local, cancellationToken);
                return local;
            }

            var cloud = row.Settings.Copy();
            if (row.UpdatedAt > cloud.UpdatedAt) cloud.UpdatedAt = row.UpdatedAt;
            if (cloud.UpdatedAt > local.UpdatedAt)
            {
                SaveLocalOnly(cloud);
                return cloud;
            }

            // Local wins on equal/newer timestamps; upload it as the latest snapshot.
            await UploadAsync(local, cancellationToken);
            return local;
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            throw;
        }
        catch
        {
            return local;
        }
        finally
        {
            _syncLock.Release();
        }
    }

    public async Task<bool> SaveAsync(
        RobotExperienceSettings settings,
        CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(settings);
        var normalized = settings.Copy();
        normalized.UpdatedAt = DateTimeOffset.UtcNow;
        SaveLocalOnly(normalized);

        if (!CanSync) return false;
        await _syncLock.WaitAsync(cancellationToken);
        try
        {
            return await UploadAsync(normalized, cancellationToken);
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            throw;
        }
        catch
        {
            return false;
        }
        finally
        {
            _syncLock.Release();
        }
    }

    private bool CanSync =>
        _account.IsAuthenticated &&
        Guid.TryParse(_account.GoogleUserId, out _) &&
        !string.IsNullOrWhiteSpace(_account.AccessToken) &&
        _config.IsConfigured;

    private string BuildUrl(string query) =>
        _config.Url!.TrimEnd('/') + "/rest/v1/robot_experience_settings" + query;

    private HttpRequestMessage CreateRequest(HttpMethod method, string url)
    {
        var request = new HttpRequestMessage(method, url);
        request.Headers.TryAddWithoutValidation("apikey", _config.AnonKey);
        request.Headers.Authorization = new AuthenticationHeaderValue("Bearer", _account.AccessToken);
        request.Headers.Accept.Add(new MediaTypeWithQualityHeaderValue("application/json"));
        return request;
    }

    private async Task<bool> UploadAsync(
        RobotExperienceSettings settings,
        CancellationToken cancellationToken)
    {
        var ownerId = Guid.Parse(_account.GoogleUserId!);
        var url = BuildUrl("?on_conflict=owner_id");
        using var request = CreateRequest(HttpMethod.Post, url);
        request.Headers.TryAddWithoutValidation("Prefer", "resolution=merge-duplicates,return=minimal");
        request.Content = new StringContent(JsonSerializer.Serialize(new CloudWriteRow
        {
            OwnerId = ownerId,
            Settings = settings.Copy(),
            UpdatedAt = settings.UpdatedAt
        }, JsonOptions), Encoding.UTF8, "application/json");

        using var response = await _http.SendAsync(request, cancellationToken);
        return response.IsSuccessStatusCode;
    }

    private static void SaveLocalOnly(RobotExperienceSettings settings) =>
        Preferences.Default.Set(LocalKey, JsonSerializer.Serialize(settings.Copy(), JsonOptions));

    private sealed class CloudRow
    {
        [JsonPropertyName("settings")] public RobotExperienceSettings? Settings { get; set; }
        [JsonPropertyName("updated_at")] public DateTimeOffset UpdatedAt { get; set; }
    }

    private sealed class CloudWriteRow
    {
        [JsonPropertyName("owner_id")] public Guid OwnerId { get; set; }
        [JsonPropertyName("settings")] public RobotExperienceSettings Settings { get; set; } = new();
        [JsonPropertyName("updated_at")] public DateTimeOffset UpdatedAt { get; set; }
    }
}
