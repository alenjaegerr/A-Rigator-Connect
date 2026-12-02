using A_Rigator_Controller.Models;

namespace A_Rigator_Controller.Services;

public interface IRobotExperienceSettingsService
{
    RobotExperienceSettings LoadLocal();
    Task<RobotExperienceSettings> LoadAsync(CancellationToken cancellationToken = default);
    Task<bool> SaveAsync(RobotExperienceSettings settings, CancellationToken cancellationToken = default);
}
