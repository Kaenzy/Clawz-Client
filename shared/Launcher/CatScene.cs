using System.Diagnostics;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Animation;
using System.Windows.Media.Media3D;
using System.Windows.Shapes;

namespace ClawzLauncher;

public sealed class CatScene : Grid
{
    private readonly OrthographicCamera camera = new(new Point3D(0,.28,20), new Vector3D(0,0,-1), new Vector3D(0,1,0),18);
    private const double RestingHeadYaw = 9;
    private readonly AxisAngleRotation3D yaw = new(new Vector3D(0,1,0), RestingHeadYaw);
    private readonly AxisAngleRotation3D pitch = new(new Vector3D(1,0,0), -2);
    private readonly TranslateTransform parallax = new();
    private readonly Storyboard drift = new();
    private Point target, look;
    private long last;
    private bool tracking, motionEnabled = true, driftStarted;
    private Window? host;
    private readonly Model3DGroup world = new();
    private string? shown;

    public bool MotionEnabled
    {
        set { motionEnabled = value; RefreshMotion(); }
    }

    public CatScene()
    {
        ClipToBounds = true;
        var field = new Canvas { Width=700, Height=370, RenderTransform=parallax };
        Children.Add(new Viewbox { Child=field, Stretch=Stretch.Fill });
        AddPrism(field,95,100,71,-15,17,.83);
        AddPrism(field,157,240,36,12,14,.63);
        AddPrism(field,201,65,17,6,18,.28);
        AddPrism(field,501,85,64,18,19,.85);
        AddPrism(field,551,237,28,-13,15,.48);
        AddPrism(field,53,219,22,8,20,.27);

        var shadow = new Ellipse { Width=182, Height=18, Fill=new RadialGradientBrush(
            Color.FromArgb(104,8,7,14),Color.FromArgb(0,8,7,14)) };
        Canvas.SetLeft(shadow,243); Canvas.SetTop(shadow,283); field.Children.Add(shadow);

        var viewport = new Viewport3D { Camera=camera, IsHitTestVisible=false };
        viewport.Children.Add(new ModelVisual3D { Content=world });
        Children.Add(viewport);
        SizeChanged += (_,_) => camera.Width=Math.Max(13, 9.4*ActualWidth/Math.Max(1,ActualHeight));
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
        // Ambient, key and rim light.
        Color[] lights = white
            ? [Color.FromRgb(150, 150, 157), Color.FromRgb(126, 123, 119), Color.FromRgb(26, 26, 36)]
            : [Color.FromRgb(159, 155, 170), Color.FromRgb(143, 141, 150), Color.FromRgb(54, 53, 72)];
        world.Children.Clear();
        world.Children.Add(new AmbientLight(lights[0]));
        world.Children.Add(new DirectionalLight(lights[1], new Vector3D(.6,-1,-1.2)));
        world.Children.Add(new DirectionalLight(lights[2], new Vector3D(-1,-.1,.3)));
        world.Children.Add(MakeSittingCat(art));
    }

    private static SolidColorBrush Brush(string hex)
    {
        var brush=new SolidColorBrush((Color)ColorConverter.ConvertFromString(hex));
        brush.Freeze();
        return brush;
    }

    private void AddPrism(Canvas canvas,double x,double y,double size,double angle,double period,double opacity)
    {
        var turn=new RotateTransform(angle);
        var travel=new TranslateTransform();
        var transforms=new TransformGroup();
        transforms.Children.Add(new SkewTransform(-8,0));
        transforms.Children.Add(turn);
        transforms.Children.Add(travel);
        var group=new Grid { Width=size, Height=size, Opacity=opacity, RenderTransform=transforms,
            RenderTransformOrigin=new Point(.5,.5) };
        Canvas.SetLeft(group,x); Canvas.SetTop(group,y);
        canvas.Children.Add(group);
        group.Children.Add(new Rectangle { RadiusX=3,RadiusY=3,Stroke=Brush("#328D83AD"),
            RenderTransform=new TranslateTransform(-3,4) });
        group.Children.Add(new Rectangle { RadiusX=3,RadiusY=3, Stroke=Brush("#687F7895"),
            Fill=new LinearGradientBrush(Color.FromArgb(22,187,177,217),Color.FromArgb(3,187,177,217),52) });
        var glint = new Rectangle { RadiusX=3,RadiusY=3, Stroke=new LinearGradientBrush(
            Color.FromArgb(210,208,195,238),Colors.Transparent,39), Opacity=.18 };
        group.Children.Add(glint);
        Animate(turn,RotateTransform.AngleProperty,angle,angle+6,period);
        Animate(travel,TranslateTransform.YProperty,0,-9,period*.85);
        Animate(glint,OpacityProperty,.12,.85,period*.47);
    }

    private void Animate(DependencyObject targetObject, DependencyProperty property, double from,double to,double seconds)
    {
        var animation=new DoubleAnimation(from,to,TimeSpan.FromSeconds(seconds)) {
            AutoReverse=true, RepeatBehavior=RepeatBehavior.Forever,
            EasingFunction=new SineEase { EasingMode=EasingMode.EaseInOut } };
        Storyboard.SetTarget(animation,targetObject);
        Storyboard.SetTargetProperty(animation,new PropertyPath(property));
        drift.Children.Add(animation);
    }

    private Model3DGroup MakeSittingCat(string file)
    {
        var art = new ResourceDictionary {
            Source = new Uri($"/ClawzLauncher;component/Art/{file}.xaml", UriKind.Relative)
        };
        var neck = (Point3D)art["Neck"];
        var aim = new Transform3DGroup();
        aim.Children.Add(new RotateTransform3D(pitch, neck));
        aim.Children.Add(new RotateTransform3D(yaw, neck));
        var head = new Model3DGroup { Transform = aim };
        head.Children.Add((Model3DGroup)art["Head"]);

        var cat = new Model3DGroup();
        cat.Children.Add((Model3DGroup)art["Body"]);
        cat.Children.Add(head);
        var pose = new Transform3DGroup();

        pose.Children.Add(new RotateTransform3D(new AxisAngleRotation3D(new Vector3D(0,1,0), -20)));
        pose.Children.Add(new RotateTransform3D(new AxisAngleRotation3D(new Vector3D(1,0,0), 8)));
        cat.Transform = pose;
        var bounds = cat.Bounds;
        double scale = 6.45 / bounds.SizeY;
        pose.Children.Add(new ScaleTransform3D(scale, scale, scale));
        pose.Children.Add(new TranslateTransform3D(-scale*(bounds.X+bounds.SizeX/2),
            .28-scale*(bounds.Y+bounds.SizeY/2), -scale*(bounds.Z+bounds.SizeZ/2)));
        return cat;
    }

    private bool CanMove => host is {IsActive:true} && host.WindowState!=WindowState.Minimized &&
        IsVisible && motionEnabled && SystemParameters.ClientAreaAnimation;

    private void HostChanged(object? sender,EventArgs e) => RefreshMotion();
    private void PreferenceChanged(object? sender,System.ComponentModel.PropertyChangedEventArgs e) => RefreshMotion();

    private void RefreshMotion()
    {
        if (CanMove)
        {
            if (!driftStarted) { drift.Begin(this,true); driftStarted=true; }
            LookAt(System.Windows.Input.Mouse.GetPosition(this));
        }
        else
        {
            if (driftStarted) { drift.Remove(this); driftStarted=false; }
            StopTracking(); target=look=new Point(); ApplyLook();
        }
    }

    public void LookAt(Point cursor)
    {
        if (!CanMove || ActualWidth<=0 || ActualHeight<=0) return;
        Aim(new Point(Math.Tanh((cursor.X/ActualWidth-.5)*3.2),Math.Tanh((cursor.Y/ActualHeight-.5)*3)));
    }

    public void Center() { if (CanMove) Aim(new Point()); }

    private void Aim(Point point)
    {
        target=point;
        if (tracking || (target-look).LengthSquared<.000004) return;
        last=Stopwatch.GetTimestamp(); tracking=true;
        CompositionTarget.Rendering+=Frame;
    }

    private void Frame(object? sender,EventArgs args)
    {
        long now=Stopwatch.GetTimestamp();
        var diff=target-look;
        if (diff.LengthSquared<.000004) { look=target; StopTracking(); }
        else look+=diff*(1-Math.Exp(-12*Stopwatch.GetElapsedTime(last,now).TotalSeconds));
        last=now; ApplyLook();
    }

    private void ApplyLook()
    {
        yaw.Angle=RestingHeadYaw+look.X*24;
        pitch.Angle=-2+look.Y*13;
        parallax.X=-look.X*6; parallax.Y=-look.Y*3;
    }

    private void StopTracking()
    {
        if (!tracking) return;
        CompositionTarget.Rendering-=Frame; tracking=false;
    }
}
