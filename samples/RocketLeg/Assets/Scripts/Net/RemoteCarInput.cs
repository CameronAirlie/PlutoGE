namespace RocketLeg.Scripts.Net;

/// <summary>
/// A remote player's driving input on the server: the latest input their client sent. If none arrives for
/// <see cref="TimeoutSeconds"/> (a stalled connection), the car lets go of everything rather than driving on.
/// </summary>
public sealed class RemoteCarInput : ICarInputSource
{
    public const float TimeoutSeconds = 0.5f;

    private CarInput _latest;
    private float _age;

    public void Receive(in CarInput input)
    {
        _latest = input.Sanitized();
        _age = 0.0f;
    }

    public void Update(float deltaTime) => _age += deltaTime;

    public CarInput Read() => _age <= TimeoutSeconds ? _latest : _latest.Released();
}
