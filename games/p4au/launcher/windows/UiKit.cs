using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Drawing.Text;
using System.Reflection;

namespace P4AuLauncher;

public static class Theme
{
    public static readonly Color Bg = Color.FromArgb(10, 10, 17);
    public static readonly Color SidebarTop = Color.FromArgb(18, 18, 32);
    public static readonly Color SidebarBottom = Color.FromArgb(13, 13, 24);
    public static readonly Color SidebarBg = Color.FromArgb(16, 16, 29);
    public static readonly Color Panel = Color.FromArgb(19, 19, 33);
    public static readonly Color PanelTop = Color.FromArgb(21, 21, 38);
    public static readonly Color PanelBottom = Color.FromArgb(18, 18, 32);
    public static readonly Color Panel2 = Color.FromArgb(24, 24, 43);
    public static readonly Color FieldBg = Color.FromArgb(15, 15, 28);
    public static readonly Color Line = Color.FromArgb(41, 41, 64);
    public static readonly Color Line2 = Color.FromArgb(57, 57, 86);
    public static readonly Color Text = Color.FromArgb(242, 242, 250);
    public static readonly Color Dim = Color.FromArgb(152, 152, 184);
    public static readonly Color Muted = Color.FromArgb(111, 111, 140);
    public static readonly Color Accent = Color.FromArgb(255, 210, 74);
    public static readonly Color Accent2 = Color.FromArgb(255, 179, 0);
    public static readonly Color Red = Color.FromArgb(255, 90, 103);
    public static readonly Color Green = Color.FromArgb(98, 224, 139);
    public static readonly Color Blue = Color.FromArgb(98, 183, 255);

    private static readonly string Family = PickFamily(new[] { "DejaVu Sans", "Segoe UI", "Arial" });
    private static readonly string MonoFamily = PickFamily(new[] { "DejaVu Sans Mono", "Consolas", "Courier New" });
    private static readonly Dictionary<(string, float, FontStyle), Font> Cache = new();

    private static string PickFamily(string[] names)
    {
        try
        {
            using var installed = new InstalledFontCollection();
            var set = new HashSet<string>(installed.Families.Select(f => f.Name), StringComparer.OrdinalIgnoreCase);
            foreach (var name in names)
                if (set.Contains(name)) return name;
        }
        catch
        {
            // fall back below
        }
        return SystemFonts.DefaultFont.FontFamily.Name;
    }

    public static Font F(float size, FontStyle style = FontStyle.Regular)
    {
        var key = (Family, size, style);
        if (!Cache.TryGetValue(key, out var font))
        {
            font = new Font(Family, size, style, GraphicsUnit.Point);
            Cache[key] = font;
        }
        return font;
    }

    public static Font Mono(float size, FontStyle style = FontStyle.Regular)
    {
        var key = (MonoFamily, size, style);
        if (!Cache.TryGetValue(key, out var font))
        {
            font = new Font(MonoFamily, size, style, GraphicsUnit.Point);
            Cache[key] = font;
        }
        return font;
    }

    public static Image LoadEmbeddedImage(string name)
    {
        try
        {
            using var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream(name);
            if (stream == null) return null;
            using var temp = new Bitmap(stream);
            return new Bitmap(temp);
        }
        catch
        {
            return null;
        }
    }

    public static GraphicsPath RoundRect(Rectangle rect, int radius)
    {
        var path = new GraphicsPath();
        if (rect.Width <= 0 || rect.Height <= 0)
        {
            path.AddRectangle(new Rectangle(rect.X, rect.Y, Math.Max(1, rect.Width), Math.Max(1, rect.Height)));
            return path;
        }
        int d = Math.Max(1, Math.Min(radius * 2, Math.Min(rect.Width, rect.Height)));
        path.AddArc(rect.X, rect.Y, d, d, 180, 90);
        path.AddArc(rect.Right - d, rect.Y, d, d, 270, 90);
        path.AddArc(rect.Right - d, rect.Bottom - d, d, d, 0, 90);
        path.AddArc(rect.X, rect.Bottom - d, d, d, 90, 90);
        path.CloseFigure();
        return path;
    }

    public static Label MakeLabel(string text, float size = 9.5f, Color? color = null,
        FontStyle style = FontStyle.Regular, bool mono = false)
    {
        return new Label
        {
            Text = text,
            AutoSize = true,
            BackColor = Color.Transparent,
            ForeColor = color ?? Text,
            Font = mono ? Mono(size, style) : F(size, style),
            Margin = Padding.Empty,
            UseMnemonic = false,
        };
    }

    public static TextBox MakeLogBox()
    {
        return new TextBox
        {
            Multiline = true,
            ReadOnly = true,
            ScrollBars = ScrollBars.Vertical,
            WordWrap = false,
            BackColor = Color.FromArgb(12, 12, 23),
            ForeColor = Color.FromArgb(199, 199, 222),
            BorderStyle = BorderStyle.FixedSingle,
            Font = Mono(8.5f),
            TabStop = false,
        };
    }
}

public enum ButtonKind
{
    Secondary,
    Accent,
    Danger,
    Ghost,
    Nav,
}

public sealed class P4Button : Button
{
    private bool _hover;
    private bool _down;
    private ButtonKind _kind = ButtonKind.Secondary;
    private bool _active;

    public ButtonKind Kind
    {
        get => _kind;
        set { _kind = value; Invalidate(); }
    }

    public bool Active
    {
        get => _active;
        set { if (_active != value) { _active = value; Invalidate(); } }
    }

    public int Radius { get; set; } = 10;

    public P4Button(string text, ButtonKind kind = ButtonKind.Secondary)
    {
        Text = text;
        _kind = kind;
        FlatStyle = FlatStyle.Flat;
        FlatAppearance.BorderSize = 0;
        FlatAppearance.MouseOverBackColor = Color.Transparent;
        FlatAppearance.MouseDownBackColor = Color.Transparent;
        SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint |
                 ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw |
                 ControlStyles.SupportsTransparentBackColor, true);
        BackColor = kind == ButtonKind.Nav ? Theme.SidebarBg : Theme.Panel;
        ForeColor = Theme.Text;
        Font = Theme.F(9.5f, FontStyle.Bold);
        Cursor = Cursors.Hand;
        TabStop = true;
        UseMnemonic = false;
    }

    protected override void OnPaintBackground(PaintEventArgs pevent)
    {
        pevent.Graphics.Clear(BackColor);
    }

    protected override void OnMouseEnter(EventArgs e)
    {
        _hover = true;
        Invalidate();
        base.OnMouseEnter(e);
    }

    protected override void OnMouseLeave(EventArgs e)
    {
        _hover = false;
        _down = false;
        Invalidate();
        base.OnMouseLeave(e);
    }

    protected override void OnMouseDown(MouseEventArgs mevent)
    {
        if (mevent.Button == MouseButtons.Left) _down = true;
        Invalidate();
        base.OnMouseDown(mevent);
    }

    protected override void OnMouseUp(MouseEventArgs mevent)
    {
        _down = false;
        Invalidate();
        base.OnMouseUp(mevent);
    }

    protected override void OnEnabledChanged(EventArgs e)
    {
        Invalidate();
        base.OnEnabledChanged(e);
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics;
        g.Clear(BackColor);
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;

        Color fillTop, fillBottom, border, textColor;
        bool gradient = false;

        if (Kind == ButtonKind.Nav)
        {
            if (Active)
            {
                fillTop = Color.FromArgb(255, 224, 120);
                fillBottom = Theme.Accent;
                gradient = true;
                border = Theme.Accent;
                textColor = Color.FromArgb(21, 21, 29);
            }
            else if (_hover || _down)
            {
                fillTop = fillBottom = Color.FromArgb(27, 27, 48);
                border = Color.Transparent;
                textColor = Color.White;
            }
            else
            {
                fillTop = fillBottom = Theme.SidebarBg;
                border = Color.Transparent;
                textColor = Color.FromArgb(199, 199, 221);
            }
        }
        else if (Kind == ButtonKind.Accent)
        {
            fillTop = _hover ? Color.FromArgb(255, 230, 140) : Color.FromArgb(255, 224, 120);
            fillBottom = _hover ? Color.FromArgb(255, 200, 50) : Color.FromArgb(243, 183, 28);
            gradient = true;
            border = Theme.Accent;
            textColor = Color.FromArgb(22, 22, 30);
            if (!Enabled)
            {
                fillTop = fillBottom = Color.FromArgb(80, 74, 47);
                border = Color.FromArgb(100, 92, 58);
                textColor = Color.FromArgb(150, 144, 120);
            }
        }
        else if (Kind == ButtonKind.Danger)
        {
            fillTop = fillBottom = _hover ? Color.FromArgb(63, 29, 39) : Color.FromArgb(42, 23, 31);
            border = Color.FromArgb(128, 62, 74);
            textColor = Color.FromArgb(255, 178, 184);
            if (!Enabled)
            {
                fillTop = fillBottom = Color.FromArgb(32, 24, 29);
                border = Color.FromArgb(62, 46, 54);
                textColor = Color.FromArgb(110, 92, 99);
            }
        }
        else if (Kind == ButtonKind.Ghost)
        {
            fillTop = fillBottom = _hover ? Color.FromArgb(34, 34, 58) : Color.FromArgb(24, 24, 42);
            border = Theme.Line;
            textColor = _hover ? Color.White : Color.FromArgb(201, 201, 223);
            if (!Enabled)
            {
                fillTop = fillBottom = Color.FromArgb(22, 22, 35);
                border = Color.FromArgb(38, 38, 55);
                textColor = Theme.Muted;
            }
        }
        else
        {
            fillTop = fillBottom = _hover ? Color.FromArgb(37, 37, 65) : Color.FromArgb(27, 27, 48);
            border = Theme.Line2;
            textColor = Theme.Text;
            if (!Enabled)
            {
                fillTop = fillBottom = Color.FromArgb(25, 25, 38);
                border = Color.FromArgb(44, 44, 62);
                textColor = Theme.Muted;
            }
        }

        var rect = new Rectangle(0, 0, Width - 1, Height - 1);
        using var path = Theme.RoundRect(rect, Kind == ButtonKind.Nav ? 11 : Radius);
        if (fillTop.A > 0)
        {
            if (gradient)
            {
                using var brush = new LinearGradientBrush(rect, fillTop, fillBottom, 90f);
                g.FillPath(brush, path);
            }
            else
            {
                using var brush = new SolidBrush(fillTop);
                g.FillPath(brush, path);
            }
        }
        if (border.A > 0)
        {
            using var pen = new Pen(border, 1f);
            g.DrawPath(pen, path);
        }
        if (Kind == ButtonKind.Nav)
        {
            using var sf = new StringFormat
            {
                Alignment = StringAlignment.Near,
                LineAlignment = StringAlignment.Center,
                Trimming = StringTrimming.EllipsisCharacter,
                FormatFlags = StringFormatFlags.NoWrap,
            };
            using var brush = new SolidBrush(textColor);
            g.DrawString(Text, Font, brush, new RectangleF(14, 0, Width - 22, Height), sf);
        }
        else
        {
            using var sf = new StringFormat
            {
                Alignment = StringAlignment.Center,
                LineAlignment = StringAlignment.Center,
                Trimming = StringTrimming.EllipsisCharacter,
                FormatFlags = StringFormatFlags.NoWrap,
            };
            using var brush = new SolidBrush(textColor);
            g.DrawString(Text, Font, brush, new RectangleF(6, 0, Width - 12, Height), sf);
        }
    }
}

public sealed class NavButton : Control
{
    private bool _hover;
    private bool _active;

    public bool Active
    {
        get => _active;
        set
        {
            if (_active != value)
            {
                _active = value;
                Invalidate();
            }
        }
    }

    public NavButton(string text)
    {
        Text = text;
        Font = Theme.F(9.2f, FontStyle.Bold);
        BackColor = Theme.SidebarBg;
        ForeColor = Theme.Text;
        Cursor = Cursors.Hand;
        TabStop = true;
        SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint |
                 ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
    }

    protected override void OnPaintBackground(PaintEventArgs pevent)
    {
        pevent.Graphics.Clear(Theme.SidebarBg);
    }

    protected override void OnMouseEnter(EventArgs e)
    {
        _hover = true;
        Invalidate();
        base.OnMouseEnter(e);
    }

    protected override void OnMouseLeave(EventArgs e)
    {
        _hover = false;
        Invalidate();
        base.OnMouseLeave(e);
    }

    protected override void OnKeyDown(KeyEventArgs e)
    {
        if (e.KeyCode == Keys.Enter || e.KeyCode == Keys.Space)
        {
            OnClick(EventArgs.Empty);
            e.Handled = true;
        }
        base.OnKeyDown(e);
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
        var rect = new Rectangle(0, 0, Width - 1, Height - 1);
        using var path = Theme.RoundRect(rect, 11);
        Color textColor;
        if (Active)
        {
            using var brush = new LinearGradientBrush(rect,
                Color.FromArgb(255, 224, 120), Theme.Accent, 90f);
            g.FillPath(brush, path);
            textColor = Color.FromArgb(21, 21, 29);
        }
        else if (_hover)
        {
            using var brush = new SolidBrush(Color.FromArgb(27, 27, 48));
            g.FillPath(brush, path);
            textColor = Color.White;
        }
        else
        {
            using var brush = new SolidBrush(Theme.SidebarBg);
            g.FillPath(brush, path);
            textColor = Color.FromArgb(199, 199, 221);
        }
        using var sf = new StringFormat
        {
            Alignment = StringAlignment.Near,
            LineAlignment = StringAlignment.Center,
            Trimming = StringTrimming.EllipsisCharacter,
            FormatFlags = StringFormatFlags.NoWrap,
        };
        using var tb = new SolidBrush(textColor);
        g.DrawString(Text, Font, tb, new RectangleF(14, 0, Width - 22, Height), sf);
    }
}

public sealed class RoundedTextBox : Panel
{
    private readonly TextBox _box = new();
    private bool _focused;

    public RoundedTextBox()
    {
        SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint |
                 ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw |
                 ControlStyles.SupportsTransparentBackColor, true);
        BackColor = Color.Transparent;
        Height = 36;
        _box.BorderStyle = BorderStyle.None;
        _box.BackColor = Theme.FieldBg;
        _box.ForeColor = Theme.Text;
        _box.Font = Theme.F(10f);
        _box.TabStop = true;
        _box.Enter += (_, _) => { _focused = true; Invalidate(); };
        _box.Leave += (_, _) => { _focused = false; Invalidate(); };
        Click += (_, _) => _box.Focus();
        Controls.Add(_box);
        LayoutBox();
    }

    public string Value
    {
        get => _box.Text;
        set => _box.Text = value ?? "";
    }

    public bool ReadOnlyValue
    {
        get => _box.ReadOnly;
        set
        {
            _box.ReadOnly = value;
            _box.ForeColor = value ? Color.FromArgb(210, 210, 228) : Theme.Text;
        }
    }

    public bool Secret
    {
        get => _box.UseSystemPasswordChar;
        set => _box.UseSystemPasswordChar = value;
    }

    public bool FocusInput()
    {
        return _box.Focus();
    }

    public void SelectAllText()
    {
        _box.SelectAll();
    }

    protected override void OnResize(EventArgs eventargs)
    {
        base.OnResize(eventargs);
        LayoutBox();
    }

    private void LayoutBox()
    {
        int h = _box.PreferredHeight;
        int x = 12;
        int w = Math.Max(10, Width - x * 2);
        int y = Math.Max(0, (Height - h) / 2);
        _box.SetBounds(x, y, w, h);
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        var rect = new Rectangle(0, 0, Width - 1, Height - 1);
        using var path = Theme.RoundRect(rect, 9);
        using (var fill = new SolidBrush(Theme.FieldBg))
            g.FillPath(fill, path);
        using var pen = new Pen(_focused ? Theme.Accent : Theme.Line2, _focused ? 1.4f : 1f);
        g.DrawPath(pen, path);
    }
}

public enum PillTone
{
    Neutral,
    Good,
    Bad,
    Warn,
}

public sealed class PillLabel : Control
{
    private PillTone _tone = PillTone.Neutral;

    public PillTone Tone
    {
        get => _tone;
        set { _tone = value; Invalidate(); }
    }

    public PillLabel()
    {
        SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint |
                 ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw |
                 ControlStyles.SupportsTransparentBackColor, true);
        BackColor = Color.Transparent;
        Font = Theme.F(8.5f, FontStyle.Bold);
        Height = 26;
        Width = 80;
        Text = "";
    }

    public void SetText(string text, PillTone tone = PillTone.Neutral)
    {
        Text = text ?? "";
        _tone = tone;
        var measured = TextRenderer.MeasureText(Text, Font, new Size(2000, 40), TextFormatFlags.NoPadding);
        Width = Math.Max(40, measured.Width + 22);
        Invalidate();
    }

    protected override void OnTextChanged(EventArgs e)
    {
        base.OnTextChanged(e);
        Invalidate();
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
        Color fill, border, text;
        switch (Tone)
        {
            case PillTone.Good:
                fill = Color.FromArgb(20, 98, 224, 139);
                border = Color.FromArgb(82, 98, 224, 139);
                text = Theme.Green;
                break;
            case PillTone.Bad:
                fill = Color.FromArgb(20, 255, 90, 103);
                border = Color.FromArgb(82, 255, 90, 103);
                text = Theme.Red;
                break;
            case PillTone.Warn:
                fill = Color.FromArgb(20, 255, 210, 74);
                border = Color.FromArgb(77, 255, 210, 74);
                text = Theme.Accent;
                break;
            default:
                fill = Color.FromArgb(24, 24, 42);
                border = Theme.Line2;
                text = Color.FromArgb(215, 215, 232);
                break;
        }
        var rect = new Rectangle(0, 0, Width - 1, Height - 1);
        using var path = Theme.RoundRect(rect, Height / 2);
        using (var b = new SolidBrush(fill)) g.FillPath(b, path);
        using (var p = new Pen(border, 1f)) g.DrawPath(p, path);
        using var sf = new StringFormat
        {
            Alignment = StringAlignment.Center,
            LineAlignment = StringAlignment.Center,
            FormatFlags = StringFormatFlags.NoWrap,
        };
        using var tb = new SolidBrush(text);
        g.DrawString(Text, Font, tb, new RectangleF(0, 0, Width, Height), sf);
    }
}

public sealed class SideStatus : Control
{
    private bool? _ok;
    private string _status = "Comprobando...";
    private string _sub = "...";

    public SideStatus()
    {
        SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint |
                 ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw |
                 ControlStyles.SupportsTransparentBackColor, true);
        BackColor = Color.Transparent;
    }

    public void Update(string status, string sub, bool? ok)
    {
        _status = status ?? "";
        _sub = sub ?? "";
        _ok = ok;
        Invalidate();
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
        var rect = new Rectangle(0, 0, Width - 1, Height - 1);
        using var path = Theme.RoundRect(rect, 13);
        using (var fill = new SolidBrush(Color.FromArgb(16, 16, 28))) g.FillPath(fill, path);
        using (var pen = new Pen(Theme.Line, 1f)) g.DrawPath(pen, path);

        Color dot = _ok == true ? Theme.Green : _ok == false ? Theme.Red : Theme.Muted;
        using (var b = new SolidBrush(dot))
            g.FillEllipse(b, 14, 18, 8, 8);
        using var sf = new StringFormat { Trimming = StringTrimming.EllipsisCharacter, FormatFlags = StringFormatFlags.NoWrap };
        using var b1 = new SolidBrush(Theme.Text);
        g.DrawString(_status, Theme.F(8.5f, FontStyle.Bold), b1, new RectangleF(29, 12, Width - 40, 20), sf);
        using var sf2 = new StringFormat
        {
            Trimming = StringTrimming.EllipsisCharacter,
            FormatFlags = StringFormatFlags.LineLimit,
        };
        using var b2 = new SolidBrush(Theme.Dim);
        g.DrawString(_sub, Theme.F(7.8f), b2, new RectangleF(14, 34, Width - 26, Height - 40), sf2);
    }
}

public sealed class CardPanel : Panel
{
    public int Radius { get; set; } = 16;
    public Color TopColor { get; set; } = Theme.Panel;
    public Color BottomColor { get; set; } = Theme.Panel;
    public Color BorderColor { get; set; } = Theme.Line;
    public bool DrawBorder { get; set; } = true;
    public Image HeroImage { get; set; }

    public CardPanel()
    {
        SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint |
                 ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw |
                 ControlStyles.SupportsTransparentBackColor, true);
        BackColor = Color.Transparent;
    }

    protected override void OnPaintBackground(PaintEventArgs e)
    {
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        if (Width <= 0 || Height <= 0) return;
        var state = g.Save();
        var rect = new Rectangle(0, 0, Width, Height);
        using var path = Theme.RoundRect(new Rectangle(0, 0, Width - 1, Height - 1), Radius);
        try
        {
            g.SetClip(path, CombineMode.Intersect);
            using (var bg = new LinearGradientBrush(rect, TopColor, BottomColor, 90f))
                g.FillRectangle(bg, rect);

            if (HeroImage != null && Width > 120)
            {
                int sideW = Math.Min((int)(Width * 0.48), Math.Max(280, Width - 260));
                sideW = Math.Max(220, sideW);
                int sideX = Width - sideW;
                var dest = new Rectangle(sideX, 0, sideW, Height);
                var src = CropToFill(HeroImage.Size, dest.Size);
                using var attrs = new ImageAttributes();
                var cm = new ColorMatrix();
                cm.Matrix00 = 1f;
                cm.Matrix11 = 1f;
                cm.Matrix22 = 1f;
                cm.Matrix33 = 0.40f;
                cm.Matrix44 = 1f;
                attrs.SetColorMatrix(cm);
                g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                g.DrawImage(HeroImage, dest, src.X, src.Y, src.Width, src.Height, GraphicsUnit.Pixel, attrs);

                var overRect = new Rectangle(sideX - 110, 0, Width - sideX + 110, Height);
                using var overlay = new LinearGradientBrush(overRect, TopColor, Color.FromArgb(0, TopColor), 0f);
                overlay.InterpolationColors = new ColorBlend
                {
                    Colors = new[]
                    {
                        TopColor,
                        Color.FromArgb(220, TopColor),
                        Color.FromArgb(120, TopColor),
                        Color.FromArgb(25, TopColor),
                        Color.FromArgb(0, TopColor),
                    },
                    Positions = new[] { 0f, 0.30f, 0.58f, 0.84f, 1f },
                };
                g.FillRectangle(overlay, overRect);
            }
        }
        finally
        {
            g.Restore(state);
        }
    }

    private static Rectangle CropToFill(Size image, Size target)
    {
        if (target.Width <= 0 || target.Height <= 0 || image.Width <= 0 || image.Height <= 0)
            return new Rectangle(0, 0, image.Width, image.Height);
        double targetAspect = (double)target.Width / target.Height;
        double imageAspect = (double)image.Width / image.Height;
        if (imageAspect > targetAspect)
        {
            int w = (int)Math.Round(image.Height * targetAspect);
            return new Rectangle((image.Width - w) / 2, 0, Math.Max(1, w), image.Height);
        }
        else
        {
            int h = (int)Math.Round(image.Width / targetAspect);
            return new Rectangle(0, (image.Height - h) / 2, image.Width, Math.Max(1, h));
        }
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        if (!DrawBorder) return;
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        using var path = Theme.RoundRect(new Rectangle(0, 0, Width - 1, Height - 1), Radius);
        using var pen = new Pen(BorderColor, 1f);
        g.DrawPath(pen, path);
    }
}

public sealed class SidebarPanel : Panel
{
    public Image Logo { get; set; }

    public SidebarPanel()
    {
        SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint |
                 ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
        BackColor = Theme.Bg;
    }

    protected override void OnPaintBackground(PaintEventArgs e)
    {
        using var brush = new SolidBrush(Theme.SidebarBg);
        e.Graphics.FillRectangle(brush, 0, 0, Width, Height);
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        base.OnPaint(e);
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;

        var logoRect = new Rectangle(22, 24, 46, 46);
        using (var path = Theme.RoundRect(logoRect, 13))
        {
            using (var fill = new SolidBrush(Color.FromArgb(24, 24, 40))) g.FillPath(fill, path);
            var state = g.Save();
            g.SetClip(path, CombineMode.Intersect);
            if (Logo != null)
            {
                var src = new Rectangle(0, 0, Logo.Width, Logo.Height);
                g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                g.DrawImage(Logo, logoRect, src, GraphicsUnit.Pixel);
            }
            g.Restore(state);
            using var pen = new Pen(Color.FromArgb(150, Theme.Accent), 1.2f);
            g.DrawPath(pen, path);
        }

        using var titleBrush = new SolidBrush(Theme.Text);
        g.DrawString("P4AU", Theme.F(16f, FontStyle.Bold), titleBrush, 80, 22);
        using var subBrush = new SolidBrush(Theme.Dim);
        g.DrawString("L A U N C H E R", Theme.F(7.2f, FontStyle.Bold), subBrush, 81, 51);
    }
}

public static class Dialogs
{
    private static Form MakeForm(IWin32Window owner, string title, int width, int height, bool resizable = false)
    {
        var f = new Form
        {
            Text = title,
            BackColor = Theme.Bg,
            ForeColor = Theme.Text,
            ClientSize = new Size(width, height),
            StartPosition = owner != null ? FormStartPosition.CenterParent : FormStartPosition.CenterScreen,
            FormBorderStyle = resizable ? FormBorderStyle.Sizable : FormBorderStyle.FixedDialog,
            MaximizeBox = resizable,
            MinimizeBox = false,
            ShowInTaskbar = false,
            Font = Theme.F(9.5f),
            Icon = MainForm.AppIcon,
        };
        if (!resizable)
        {
            f.MinimumSize = f.Size;
            f.MaximumSize = f.Size;
        }
        return f;
    }

    public static void Info(IWin32Window owner, string title, string message, bool error = false)
    {
        int width = 520;
        var msgFont = Theme.F(10f);
        var measured = TextRenderer.MeasureText(message ?? "", msgFont, new Size(width - 56, 0),
            TextFormatFlags.WordBreak | TextFormatFlags.NoPadding);
        int height = 92 + Math.Max(40, measured.Height) + 50;
        using var f = MakeForm(owner, title, width, height);
        var titleLabel = Theme.MakeLabel(title, 12f, error ? Theme.Red : Theme.Text, FontStyle.Bold);
        titleLabel.Location = new Point(28, 22);
        f.Controls.Add(titleLabel);
        var msg = Theme.MakeLabel(message ?? "", 10f, Theme.Dim);
        msg.AutoSize = false;
        msg.Location = new Point(28, 60);
        msg.Size = new Size(width - 56, Math.Max(40, measured.Height) + 8);
        f.Controls.Add(msg);
        var ok = new P4Button("Cerrar", ButtonKind.Accent) { Size = new Size(110, 36), DialogResult = DialogResult.OK };
        ok.Location = new Point(width - 28 - 110, height - 26 - 36);
        f.Controls.Add(ok);
        f.AcceptButton = ok;
        f.CancelButton = ok;
        f.ShowDialog(owner);
    }

    public static bool Confirm(IWin32Window owner, string title, string message)
    {
        int width = 520;
        var msgFont = Theme.F(10f);
        var measured = TextRenderer.MeasureText(message ?? "", msgFont, new Size(width - 56, 0),
            TextFormatFlags.WordBreak | TextFormatFlags.NoPadding);
        int height = 92 + Math.Max(40, measured.Height) + 50;
        using var f = MakeForm(owner, title, width, height);
        var titleLabel = Theme.MakeLabel(title, 12f, Theme.Text, FontStyle.Bold);
        titleLabel.Location = new Point(28, 22);
        f.Controls.Add(titleLabel);
        var msg = Theme.MakeLabel(message ?? "", 10f, Theme.Dim);
        msg.AutoSize = false;
        msg.Location = new Point(28, 60);
        msg.Size = new Size(width - 56, Math.Max(40, measured.Height) + 8);
        f.Controls.Add(msg);
        var cancel = new P4Button("Cancelar", ButtonKind.Secondary) { Size = new Size(110, 36), DialogResult = DialogResult.Cancel };
        cancel.Location = new Point(width - 28 - 110, height - 26 - 36);
        var ok = new P4Button("Aceptar", ButtonKind.Accent) { Size = new Size(110, 36), DialogResult = DialogResult.OK };
        ok.Location = new Point(cancel.Left - 12 - 110, height - 26 - 36);
        f.Controls.Add(cancel);
        f.Controls.Add(ok);
        f.AcceptButton = ok;
        f.CancelButton = cancel;
        return f.ShowDialog(owner) == DialogResult.OK;
    }

    public static void ShowText(IWin32Window owner, string title, string text)
    {
        using var f = MakeForm(owner, title, 920, 620, resizable: true);
        f.MinimumSize = new Size(640, 420);
        var box = Theme.MakeLogBox();
        box.WordWrap = false;
        box.ScrollBars = ScrollBars.Both;
        box.Text = text ?? "";
        box.Dock = DockStyle.Fill;
        var footer = new Panel { Dock = DockStyle.Bottom, Height = 56, BackColor = Theme.Bg };
        var close = new P4Button("Cerrar", ButtonKind.Accent) { Size = new Size(110, 36), DialogResult = DialogResult.OK };
        close.Location = new Point(920 - 24 - 110, 10);
        close.Anchor = AnchorStyles.Top | AnchorStyles.Right;
        footer.Controls.Add(close);
        var body = new Panel { Dock = DockStyle.Fill, Padding = new Padding(20, 16, 20, 8), BackColor = Theme.Bg };
        body.Controls.Add(box);
        f.Controls.Add(body);
        f.Controls.Add(footer);
        f.AcceptButton = close;
        f.CancelButton = close;
        f.Shown += (_, _) =>
        {
            box.SelectionStart = box.TextLength;
            box.ScrollToCaret();
        };
        f.ShowDialog(owner);
    }
}
