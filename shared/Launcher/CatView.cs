using System.Diagnostics;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Media3D;

namespace ClawzLauncher;

/// <summary>A scene with the sitting cat, whose head follows the cursor. It only moves in the window in front, and nothing is
/// drawn again while the cursor stands still.</summary>
public abstract class CatView : Grid
{
    protected const double RestingYaw = 9, RestingPitch = -2;
    protected readonly AxisAngleRotation3D yaw = new(new Vector3D(0,1,0), RestingYaw);
    protected readonly AxisAngleRotation3D pitch = new(new Vector3D(1,0,0), RestingPitch);
    protected readonly Model3DGroup world = new();
    protected Point look; // where it looks, zero = at rest; what it means is up to the scene
    private Point target;
    private long last;
    private TimeSpan pause; // between two pictures: as many as the screen shows, 20 a second where the processor has to draw them
    private bool tracking, motionEnabled = true;
    private Window? host;
    private string? shown;

    public bool MotionEnabled
    {
        set { motionEnabled = value; RefreshMotion(); }
    }

    /// <summary>No graphics card, or one that is too old.</summary>
    protected static bool DrawnByProcessor => RenderCapability.Tier>>16 < 2 || RenderOptions.ProcessRenderMode == System.Windows.Interop.RenderMode.SoftwareOnly;

    protected CatView()
    {
        Loaded += (_,_) => {
            host=Window.GetWindow(this);
            if (host!=null) { host.StateChanged+=HostChanged; host.Activated+=HostChanged; host.Deactivated+=HostChanged; }
            SystemParameters.StaticPropertyChanged+=PreferenceChanged;
            RefreshMotion();
        };
        Unloaded += (_,_) => {
            if (host!=null) { host.StateChanged-=HostChanged; host.Activated-=HostChanged; host.Deactivated-=HostChanged; }
            SystemParameters.StaticPropertyChanged-=PreferenceChanged;
            host=null;
            RefreshMotion();
        };
        IsVisibleChanged += (_,_) => RefreshMotion();
    }

    /// <summary>The black cat sits for 1.1.5, the white one for the GDK versions.</summary>
    public void ShowCat(bool white)
    {
        string art = white ? "WhiteCat" : "BlackCat";
        if (shown == art) return;
        shown = art;
        world.Children.Clear();
        foreach (var light in Lights(white)) world.Children.Add(light);
        var parts = Art(art);
        var neck = (Point3D)parts["Neck"];
        var aim = new Transform3DGroup();
        aim.Children.Add(new RotateTransform3D(pitch, neck));
        aim.Children.Add(new RotateTransform3D(yaw, neck));
        var head = new Model3DGroup { Transform = aim };
        head.Children.Add((Model3DGroup)parts["Head"]);
        Dress(head);
        var cat = new Model3DGroup();
        cat.Children.Add((Model3DGroup)parts["Body"]);
        cat.Children.Add(head);
        Place(cat);
        world.Children.Add(cat);
    }

    protected abstract Light[] Lights(bool white);
    protected abstract void Place(Model3DGroup cat);
    /// <summary>What the cat wears on its head.</summary>
    protected virtual void Dress(Model3DGroup head) { }
    /// <summary>The look at a cursor, in this element's units.</summary>
    protected abstract Point Toward(Point cursor);
    protected abstract void ApplyLook();
    protected virtual void MotionChanged(bool on) { }

    protected static ResourceDictionary Art(string file) => new() { Source = new Uri($"/ClawzLauncher;component/Art/{file}.xaml", UriKind.Relative) };

    private bool CanMove => host is {IsActive:true} && host.WindowState!=WindowState.Minimized &&
        IsVisible && motionEnabled && SystemParameters.ClientAreaAnimation;

    private void HostChanged(object? sender,EventArgs e) => RefreshMotion();
    private void PreferenceChanged(object? sender,System.ComponentModel.PropertyChangedEventArgs e) => RefreshMotion();

    private void RefreshMotion()
    {
        bool on = CanMove;
        MotionChanged(on);
        if (on) LookAt(System.Windows.Input.Mouse.GetPosition(this));
        else { StopTracking(); target=look=new Point(); ApplyLook(); }
    }

    public void LookAt(Point cursor)
    {
        if (CanMove && ActualWidth>0 && ActualHeight>0) Aim(Toward(cursor));
    }

    public void Center() { if (CanMove) Aim(new Point()); }

    private void Aim(Point point)
    {
        target=point;
        if (tracking || (target-look).LengthSquared<.000004) return;
        last=Stopwatch.GetTimestamp(); tracking=true;
        pause = TimeSpan.FromMilliseconds(DrawnByProcessor ? 45 : 0);
        CompositionTarget.Rendering+=Frame;
    }

    private void Frame(object? sender,EventArgs args)
    {
        long now=Stopwatch.GetTimestamp();
        if (Stopwatch.GetElapsedTime(last,now)<pause) return;
        var diff=target-look;
        if (diff.LengthSquared<.000004) { look=target; StopTracking(); }
        else look+=diff*(1-Math.Exp(-12*Stopwatch.GetElapsedTime(last,now).TotalSeconds));
        last=now; ApplyLook();
    }

    private void StopTracking()
    {
        if (!tracking) return;
        CompositionTarget.Rendering-=Frame; tracking=false;
    }
}
