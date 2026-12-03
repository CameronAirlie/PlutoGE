using RocketLeg.Scripts.Net;

namespace RocketLeg.Scripts.Settings;

/// <summary>Overall graphics quality. <see cref="SceneDefault"/> keeps what the scene authored.</summary>
public enum QualityLevel
{
    SceneDefault,
    Low,
    Medium,
    High,
    Ultra,
    /// <summary>Individual options were changed from a preset.</summary>
    Custom,
}

/// <summary>How the ball cam button works: press to switch, or ball cam only while it is held.</summary>
public enum BallCamMode
{
    Toggle,
    Hold,
}

/// <summary>
/// The player's preferences, saved as JSON in the per-user project data folder. Plain data: applying it is
/// <see cref="SettingsApplier"/>'s job and the settings screen is built from <see cref="SettingsCatalog"/>.
/// Add a preference by adding a property here, a line in the catalog and, if the engine needs telling, a line in
/// the applier. Unknown or missing JSON properties fall back to these defaults, so old files keep loading.
/// </summary>
public sealed class GameSettings
{
    // Graphics. The detail options are what a preset expands to; changing one switches Quality to Custom.
    public QualityLevel Quality { get; set; } = QualityLevel.SceneDefault;
    /// <summary>0..3: the shadow resolution of the Low..Ultra presets.</summary>
    public int ShadowQuality { get; set; } = 2;
    public bool AmbientOcclusion { get; set; } = true;
    public bool GlobalIllumination { get; set; } = true;
    public bool Reflections { get; set; } = true;
    public bool Volumetrics { get; set; } = true;
    public bool Bloom { get; set; } = true;
    public bool MotionBlur { get; set; } = true;
    public bool DepthOfField { get; set; } = true;
    public bool ContactShadows { get; set; } = true;
    /// <summary>The detail grass growing on the pitch (PitchGrassSetting); off leaves the textured turf alone.</summary>
    public bool PitchGrass { get; set; } = true;
    /// <summary>A key from <see cref="SettingsCatalog.Upscalers"/>; "default" keeps the project's setting.</summary>
    public string Upscaler { get; set; } = "default";

    // Display
    public bool Fullscreen { get; set; }
    public bool VSync { get; set; }
    /// <summary>Frames per second; 0 is unlimited.</summary>
    public int FrameRateLimit { get; set; }

    // Audio
    public float MasterVolume { get; set; } = 0.8f;

    // Camera (RocketChaseCamera reads these live)
    public float FieldOfView { get; set; } = 72.0f;
    public bool BallCamByDefault { get; set; } = true;
    /// <summary>Metres behind the car.</summary>
    public float CameraDistance { get; set; } = 8.5f;
    /// <summary>Metres above the car.</summary>
    public float CameraHeight { get; set; } = 3.3f;
    /// <summary>Degrees the view tilts down (negative) or up from aiming at the car.</summary>
    public float CameraAngle { get; set; } = -3.0f;
    /// <summary>0..1: at 1 the camera stays locked behind the car; lower lets it fall back at speed.</summary>
    public float CameraStiffness { get; set; } = 0.45f;
    /// <summary>How fast the right stick swivels the camera (1..10).</summary>
    public float CameraSwivelSpeed { get; set; } = 5.0f;
    /// <summary>How fast the camera swings between car and ball cam (0.5..3).</summary>
    public float CameraTransitionSpeed { get; set; } = 1.2f;
    public BallCamMode BallCamMode { get; set; } = BallCamMode.Toggle;
    public bool CameraShake { get; set; } = true;

    public bool ShowControlsOnStart { get; set; } = true;

    // Online: remembered from the last host or join.
    public string PlayerName { get; set; } = "PLAYER";
    public string LastAddress { get; set; } = "127.0.0.1";
    public int Port { get; set; } = NetProtocol.DefaultPort;

    public GameSettings Clone() => (GameSettings)MemberwiseClone();
}
