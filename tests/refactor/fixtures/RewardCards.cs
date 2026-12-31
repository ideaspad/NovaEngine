using Nova.Gameplay;

// Project-owned fixture. No network, persistent balance or real reward service.
internal sealed class RewardCards(bool enabled)
{
    private readonly UiContext ui = new();
    private readonly VfxPool stars = new(12);
    private readonly UiButton[] buttons = [
        new(16, new UiRect(180, 238, 120, 64)),
        new(17, new UiRect(660, 238, 120, 64), enabled)
    ];
    private uint click;
    private int requests, left, right, bursts;
    private string? request, reason;
    private string result = enabled ? "idle" : "disabled";

    public void Tap(ref GameFrame frame)
    {
        ui.Update(ref frame, buttons);
        for (int i = 0; i < frame.EdgeCount; ++i)
        {
            uint target = ui.ClickedButton(i);
            if (target == 0 || request != null) continue;
            click = target;
            request = $"{target}:{++requests}";
            result = "pending";
        }
    }

    public void Receive(string id, bool granted, string? error)
    {
        if (id != request || result != "pending") return;
        if (!granted)
        {
            result = "denied";
            reason = error;
            return;
        }
        result = "granted";
        if (click == 16) ++left;
        else ++right;
        ++bursts;
        stars.Burst(click == 16 ? 240 : 720, 270, 12, new VfxStyle(Texture: 14, Lifetime: 0.5f));
    }

    public void Advance(float seconds) => stars.Update(seconds);

    public object State() => new { click, requests, request, result, reason, left, right, bursts, stars = stars.Count };

    public void Draw(ref GameFrame frame)
    {
        foreach (UiButton button in buttons)
        {
            UiRect b = button.Bounds;
            frame.Draw(button.Id, b.X, b.Y, b.Width, b.Height, texture: 5);
        }
        stars.Draw(ref frame, 100);
    }
}
