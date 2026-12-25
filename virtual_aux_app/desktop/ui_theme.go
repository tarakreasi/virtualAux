package main

import (
	"bytes"
	"fmt"
	"image"
	"image/color"
	"image/png"
	"math"
	"sync"
	"time"

	"fyne.io/fyne/v2"
	"fyne.io/fyne/v2/canvas"
	"fyne.io/fyne/v2/container"
	"fyne.io/fyne/v2/theme"
	"fyne.io/fyne/v2/widget"
)

// Sony Ipela inspired gunmetal & beveled cobalt studio theme for 24/7 LAN audio.
type virtualAuxTheme struct{}

var _ fyne.Theme = (*virtualAuxTheme)(nil)

func (t *virtualAuxTheme) Color(name fyne.ThemeColorName, _ fyne.ThemeVariant) color.Color {
	switch name {
	case theme.ColorNameBackground:
		return color.NRGBA{R: 18, G: 19, B: 22, A: 255} // #121316 Gunmetal Base
	case theme.ColorNameOverlayBackground, theme.ColorNameMenuBackground:
		return color.NRGBA{R: 31, G: 34, B: 40, A: 255} // #1F2228 Card Surface
	case theme.ColorNameHeaderBackground:
		return color.NRGBA{R: 35, G: 38, B: 46, A: 255} // #23262E Header Steel
	case theme.ColorNameButton:
		return color.NRGBA{R: 45, G: 49, B: 58, A: 255} // #2D313A Chassis Button
	case theme.ColorNameDisabledButton:
		return color.NRGBA{R: 26, G: 29, B: 35, A: 255}
	case theme.ColorNameInputBackground:
		return color.NRGBA{R: 19, G: 21, B: 25, A: 255} // #131519 Input Well
	case theme.ColorNameInputBorder, theme.ColorNameSeparator:
		return color.NRGBA{R: 52, G: 56, B: 66, A: 255} // #343842 Steel Border
	case theme.ColorNamePrimary, theme.ColorNameHyperlink:
		return color.NRGBA{R: 59, G: 102, B: 212, A: 255} // #3B66D4 Ipela Cobalt
	case theme.ColorNameFocus:
		return color.NRGBA{R: 96, G: 165, B: 250, A: 150} // #60A5FA Focus Ring
	case theme.ColorNameHover:
		return color.NRGBA{R: 96, G: 133, B: 234, A: 35}
	case theme.ColorNameSelection:
		return color.NRGBA{R: 59, G: 102, B: 212, A: 90}
	case theme.ColorNameForeground:
		return color.NRGBA{R: 241, G: 243, B: 245, A: 255} // #F1F3F5 Crisp White
	case theme.ColorNamePlaceHolder, theme.ColorNameDisabled:
		return color.NRGBA{R: 154, G: 161, B: 173, A: 255} // #9AA1AD Cool Muted
	case theme.ColorNameSuccess:
		return color.NRGBA{R: 16, G: 185, B: 129, A: 255} // #10B981 Signal Green
	case theme.ColorNameWarning:
		return color.NRGBA{R: 245, G: 158, B: 11, A: 255} // #F59E0B Amber
	case theme.ColorNameError:
		return color.NRGBA{R: 220, G: 38, B: 38, A: 255} // #DC2626 Crimson
	default:
		return theme.DefaultTheme().Color(name, theme.VariantDark)
	}
}

func (t *virtualAuxTheme) Font(style fyne.TextStyle) fyne.Resource {
	return theme.DefaultTheme().Font(style)
}

func (t *virtualAuxTheme) Icon(name fyne.ThemeIconName) fyne.Resource {
	return theme.DefaultTheme().Icon(name)
}

func (t *virtualAuxTheme) Size(name fyne.ThemeSizeName) float32 {
	switch name {
	case theme.SizeNamePadding:
		return 4
	case theme.SizeNameInnerPadding:
		return 7
	case theme.SizeNameText:
		return 13
	case theme.SizeNameCaptionText:
		return 11
	case theme.SizeNameHeadingText:
		return 17
	case theme.SizeNameSubHeadingText:
		return 14
	default:
		return theme.DefaultTheme().Size(name)
	}
}

// makeSectionPanel wraps content in a crisp Sony Ipela gunmetal module panel.
func makeSectionPanel(title string, body fyne.CanvasObject) fyne.CanvasObject {
	bg := canvas.NewRectangle(color.NRGBA{R: 31, G: 34, B: 40, A: 255}) // #1F2228
	bg.StrokeColor = color.NRGBA{R: 52, G: 56, B: 66, A: 255}           // #343842
	bg.StrokeWidth = 1
	bg.CornerRadius = 4

	hdr := canvas.NewText(title, color.NRGBA{R: 154, G: 161, B: 173, A: 255}) // #9AA1AD
	hdr.TextSize = 10.5
	hdr.TextStyle = fyne.TextStyle{Bold: true, Monospace: true}

	inner := container.NewPadded(container.NewVBox(hdr, body))
	return container.NewStack(bg, inner)
}

// StatusBadge renders a compact hardware LED bezel indicator (STANDBY / ON AIR / SYNCING / ERROR).
type StatusBadge struct {
	mu   sync.Mutex
	bg   *canvas.Rectangle
	led  *canvas.Rectangle
	txt  *canvas.Text
	root fyne.CanvasObject
}

func NewStatusBadge(initial string) *StatusBadge {
	bg := canvas.NewRectangle(color.NRGBA{R: 20, G: 22, B: 27, A: 255})
	bg.StrokeColor = color.NRGBA{R: 52, G: 57, B: 68, A: 255}
	bg.StrokeWidth = 1
	bg.CornerRadius = 3
	bg.SetMinSize(fyne.NewSize(116, 26))

	led := canvas.NewRectangle(color.NRGBA{R: 82, G: 88, B: 102, A: 255})
	led.CornerRadius = 4
	led.SetMinSize(fyne.NewSize(8, 8))

	txt := canvas.NewText(initial, color.NRGBA{R: 209, G: 213, B: 219, A: 255})
	txt.TextSize = 11
	txt.TextStyle = fyne.TextStyle{Bold: true, Monospace: true}
	txt.Alignment = fyne.TextAlignCenter

	row := container.NewCenter(container.NewHBox(container.NewCenter(led), txt))
	return &StatusBadge{
		bg:   bg,
		led:  led,
		txt:  txt,
		root: container.NewStack(bg, row),
	}
}

func (b *StatusBadge) Object() fyne.CanvasObject { return b.root }

func (b *StatusBadge) Set(label string, kind string) {
	b.mu.Lock()
	defer b.mu.Unlock()
	switch kind {
	case "live":
		b.bg.FillColor = color.NRGBA{R: 20, G: 83, B: 45, A: 255}
		b.bg.StrokeColor = color.NRGBA{R: 34, G: 197, B: 94, A: 255}
		b.led.FillColor = color.NRGBA{R: 16, G: 185, B: 129, A: 255}
		b.txt.Color = color.NRGBA{R: 187, G: 247, B: 208, A: 255}
	case "warn":
		b.bg.FillColor = color.NRGBA{R: 30, G: 58, B: 138, A: 255}
		b.bg.StrokeColor = color.NRGBA{R: 96, G: 165, B: 250, A: 255}
		b.led.FillColor = color.NRGBA{R: 96, G: 165, B: 250, A: 255}
		b.txt.Color = color.NRGBA{R: 191, G: 219, B: 254, A: 255}
	case "error":
		b.bg.FillColor = color.NRGBA{R: 127, G: 29, B: 29, A: 255}
		b.bg.StrokeColor = color.NRGBA{R: 239, G: 68, B: 68, A: 255}
		b.led.FillColor = color.NRGBA{R: 239, G: 68, B: 68, A: 255}
		b.txt.Color = color.NRGBA{R: 254, G: 202, B: 202, A: 255}
	default: // idle
		b.bg.FillColor = color.NRGBA{R: 48, G: 52, B: 61, A: 255}
		b.bg.StrokeColor = color.NRGBA{R: 60, G: 66, B: 80, A: 255}
		b.led.FillColor = color.NRGBA{R: 138, G: 146, B: 160, A: 255}
		b.txt.Color = color.NRGBA{R: 209, G: 213, B: 219, A: 255}
	}
	b.txt.Text = label
	b.bg.Refresh()
	b.led.Refresh()
	b.txt.Refresh()
}

// SafeStatusLine renders single-line status text using mutex-protected canvas.Text
// (avoids Fyne v2.4 RichText rowBounds concurrent slice-bounds panics).
type SafeStatusLine struct {
	widget.BaseWidget
	mu   sync.Mutex
	text string
}

func NewSafeStatusLine(initial string) *SafeStatusLine {
	s := &SafeStatusLine{text: initial}
	s.ExtendBaseWidget(s)
	return s
}

func (s *SafeStatusLine) SetText(text string) {
	s.mu.Lock()
	changed := s.text != text
	s.text = text
	s.mu.Unlock()
	if changed {
		s.Refresh()
	}
}

func (s *SafeStatusLine) CreateRenderer() fyne.WidgetRenderer {
	t := canvas.NewText("", color.NRGBA{R: 226, G: 232, B: 240, A: 255})
	t.TextSize = 13
	t.Alignment = fyne.TextAlignLeading
	return &safeStatusRenderer{line: s, txt: t, objs: []fyne.CanvasObject{t}}
}

type safeStatusRenderer struct {
	renderMu sync.Mutex
	line     *SafeStatusLine
	txt      *canvas.Text
	objs     []fyne.CanvasObject
}

func (r *safeStatusRenderer) Layout(sz fyne.Size) {
	r.renderMu.Lock()
	r.txt.Resize(sz)
	r.txt.Move(fyne.NewPos(0, 2))
	r.renderMu.Unlock()
	r.Refresh()
}

func (r *safeStatusRenderer) MinSize() fyne.Size {
	return fyne.NewSize(120, 22)
}

func (r *safeStatusRenderer) Refresh() {
	r.line.mu.Lock()
	full := r.line.text
	r.line.mu.Unlock()

	r.renderMu.Lock()
	maxW := r.txt.Size().Width
	display := full
	if maxW > 40 {
		runes := []rune(full)
		if fyne.MeasureText(full, r.txt.TextSize, r.txt.TextStyle).Width > maxW {
			lo, hi := 0, len(runes)
			for lo < hi {
				mid := (lo + hi + 1) / 2
				cand := string(runes[:mid]) + "..."
				if fyne.MeasureText(cand, r.txt.TextSize, r.txt.TextStyle).Width <= maxW {
					lo = mid
				} else {
					hi = mid - 1
				}
			}
			display = string(runes[:lo]) + "..."
		}
	}
	r.txt.Text = display
	r.renderMu.Unlock()
	r.txt.Refresh()
}

func (r *safeStatusRenderer) Objects() []fyne.CanvasObject { return r.objs }
func (r *safeStatusRenderer) Destroy()                     {}

// LedVUMeter renders a 24-segment studio LED bar (Green -> Amber -> Red) with peak-hold and dBFS readout.
type LedVUMeter struct {
	widget.BaseWidget
	mu       sync.Mutex
	levelDB  float64
	peakSeg  int
	peakTime time.Time
}

const vuSegments = 24

func NewLedVUMeter() *LedVUMeter {
	m := &LedVUMeter{levelDB: -100.0, peakSeg: -1}
	m.ExtendBaseWidget(m)
	return m
}

func (m *LedVUMeter) SetLevelDB(db float64) {
	if db < -100 {
		db = -100
	}
	if db > 0 {
		db = 0
	}
	seg := dbToSegment(db)
	now := time.Now()
	m.mu.Lock()
	m.levelDB = db
	if seg >= m.peakSeg {
		m.peakSeg = seg
		m.peakTime = now
	} else if now.Sub(m.peakTime) > 650*time.Millisecond {
		if m.peakSeg > seg {
			m.peakSeg--
		}
		m.peakTime = now.Add(-580 * time.Millisecond)
	}
	m.mu.Unlock()
	m.Refresh()
}

func dbToSegment(db float64) int {
	if db <= -60.0 {
		return -1
	}
	norm := (db + 60.0) / 60.0
	s := int(math.Round(norm * float64(vuSegments-1)))
	if s < 0 {
		return 0
	}
	if s >= vuSegments {
		return vuSegments - 1
	}
	return s
}

func (m *LedVUMeter) CreateRenderer() fyne.WidgetRenderer {
	bars := make([]*canvas.Rectangle, vuSegments)
	ticks := []*canvas.Text{
		canvas.NewText("-48", color.NRGBA{R: 138, G: 146, B: 160, A: 255}),
		canvas.NewText("-24", color.NRGBA{R: 138, G: 146, B: 160, A: 255}),
		canvas.NewText("-12", color.NRGBA{R: 138, G: 146, B: 160, A: 255}),
		canvas.NewText("-6", color.NRGBA{R: 245, G: 158, B: 11, A: 255}),
		canvas.NewText("0", color.NRGBA{R: 239, G: 68, B: 68, A: 255}),
	}
	objs := make([]fyne.CanvasObject, 0, vuSegments+len(ticks)+2)
	bg := canvas.NewRectangle(color.NRGBA{R: 14, G: 16, B: 19, A: 255}) // #0E1013 Vu Well
	bg.CornerRadius = 3
	bg.StrokeColor = color.NRGBA{R: 60, G: 65, B: 77, A: 255}
	bg.StrokeWidth = 1
	objs = append(objs, bg)

	for i := 0; i < vuSegments; i++ {
		r := canvas.NewRectangle(ledDimColor(i))
		r.CornerRadius = 1
		bars[i] = r
		objs = append(objs, r)
	}
	for _, tk := range ticks {
		tk.TextSize = 9
		tk.TextStyle = fyne.TextStyle{Monospace: true}
		tk.Alignment = fyne.TextAlignCenter
		objs = append(objs, tk)
	}
	dbTxt := canvas.NewText("-inf dB", color.NRGBA{R: 154, G: 161, B: 173, A: 255})
	dbTxt.TextSize = 11.5
	dbTxt.TextStyle = fyne.TextStyle{Monospace: true, Bold: true}
	dbTxt.Alignment = fyne.TextAlignTrailing
	objs = append(objs, dbTxt)

	return &ledVURenderer{
		meter: m,
		bg:    bg,
		bars:  bars,
		ticks: ticks,
		dbTxt: dbTxt,
		objs:  objs,
	}
}

func ledLitColor(idx int) color.NRGBA {
	switch {
	case idx >= 21:
		return color.NRGBA{R: 239, G: 68, B: 68, A: 255} // #EF4444 Red
	case idx >= 17:
		return color.NRGBA{R: 245, G: 158, B: 11, A: 255} // #F59E0B Amber
	default:
		return color.NRGBA{R: 16, G: 185, B: 129, A: 255} // #10B981 Green
	}
}

func ledDimColor(idx int) color.NRGBA {
	switch {
	case idx >= 21:
		return color.NRGBA{R: 46, G: 25, B: 28, A: 255}
	case idx >= 17:
		return color.NRGBA{R: 46, G: 36, B: 20, A: 255}
	default:
		return color.NRGBA{R: 28, G: 32, B: 40, A: 255} // #1C2028
	}
}

type ledVURenderer struct {
	renderMu sync.Mutex
	meter    *LedVUMeter
	bg       *canvas.Rectangle
	bars     []*canvas.Rectangle
	ticks    []*canvas.Text
	dbTxt    *canvas.Text
	objs     []fyne.CanvasObject
}

func (r *ledVURenderer) Layout(sz fyne.Size) {
	r.bg.Resize(sz)
	r.bg.Move(fyne.NewPos(0, 0))

	const padX float32 = 8
	const padY float32 = 5
	const scaleH float32 = 12
	const textW float32 = 64
	const gap float32 = 2.5

	barAreaW := sz.Width - padX*2 - textW - 8
	if barAreaW < 40 {
		barAreaW = 40
	}
	segW := (barAreaW - gap*float32(vuSegments-1)) / float32(vuSegments)
	if segW < 2 {
		segW = 2
	}
	segH := sz.Height - padY*2 - scaleH
	if segH < 8 {
		segH = 8
	}
	for i, b := range r.bars {
		x := padX + float32(i)*(segW+gap)
		b.Resize(fyne.NewSize(segW, segH))
		b.Move(fyne.NewPos(x, padY))
	}
	tickIdx := []int{4, 14, 19, 21, 23}
	for ti, tk := range r.ticks {
		idx := tickIdx[ti]
		cx := padX + float32(idx)*(segW+gap) + segW/2
		tk.Resize(fyne.NewSize(26, scaleH))
		tk.Move(fyne.NewPos(cx-13, padY+segH+1))
	}
	r.dbTxt.Resize(fyne.NewSize(textW, segH+scaleH))
	r.dbTxt.Move(fyne.NewPos(sz.Width-padX-textW, padY+1))
}

func (r *ledVURenderer) MinSize() fyne.Size {
	return fyne.NewSize(260, 38)
}

func (r *ledVURenderer) Refresh() {
	r.meter.mu.Lock()
	db := r.meter.levelDB
	peak := r.meter.peakSeg
	r.meter.mu.Unlock()

	r.renderMu.Lock()
	lit := dbToSegment(db)
	for i, b := range r.bars {
		if i <= lit || (peak >= 0 && i == peak) {
			b.FillColor = ledLitColor(i)
		} else {
			b.FillColor = ledDimColor(i)
		}
	}
	if db <= -65.0 {
		r.dbTxt.Text = "-inf dB"
		r.dbTxt.Color = color.NRGBA{R: 130, G: 145, B: 162, A: 255}
	} else {
		r.dbTxt.Text = fmt.Sprintf("%5.1f dB", db)
		if db >= -3.0 {
			r.dbTxt.Color = color.NRGBA{R: 248, G: 113, B: 113, A: 255}
		} else {
			r.dbTxt.Color = color.NRGBA{R: 226, G: 232, B: 240, A: 255}
		}
	}
	r.renderMu.Unlock()

	for _, b := range r.bars {
		b.Refresh()
	}
	r.dbTxt.Refresh()
}

func (r *ledVURenderer) Objects() []fyne.CanvasObject { return r.objs }
func (r *ledVURenderer) Destroy()                     {}

// appIconResource procedurally draws a sharp 64x64 hardware rack audio-jack bridge icon.
func appIconResource() fyne.Resource {
	const sz = 64
	img := image.NewNRGBA(image.Rect(0, 0, sz, sz))

	bg := color.NRGBA{R: 31, G: 34, B: 40, A: 255}     // #1F2228 Gunmetal Chassis
	border := color.NRGBA{R: 59, G: 102, B: 212, A: 255} // #3B66D4 Ipela Cobalt
	ring := color.NRGBA{R: 241, G: 243, B: 245, A: 255}  // #F1F3F5 Steel
	led := color.NRGBA{R: 16, G: 185, B: 129, A: 255}    // #10B981 Link LED

	for y := 0; y < sz; y++ {
		for x := 0; x < sz; x++ {
			dx, dy := 0.0, 0.0
			const rad = 8.0
			if float64(x) < rad {
				dx = rad - float64(x)
			} else if float64(x) > float64(sz-1)-rad {
				dx = float64(x) - (float64(sz-1) - rad)
			}
			if float64(y) < rad {
				dy = rad - float64(y)
			} else if float64(y) > float64(sz-1)-rad {
				dy = float64(y) - (float64(sz-1) - rad)
			}
			if math.Hypot(dx, dy) <= rad {
				if x <= 2 || x >= sz-3 || y <= 2 || y >= sz-3 {
					img.SetNRGBA(x, y, border)
				} else {
					img.SetNRGBA(x, y, bg)
				}
			}
		}
	}

	// Concentric AUX jack + signal bridge trace
	cx, cy := 32.0, 32.0
	for y := 8; y < sz-8; y++ {
		for x := 8; x < sz-8; x++ {
			d := math.Hypot(float64(x)-cx, float64(y)-cy)
			if d >= 14.5 && d <= 18.0 {
				img.SetNRGBA(x, y, ring)
			} else if d >= 8.5 && d <= 11.2 {
				img.SetNRGBA(x, y, border)
			} else if d <= 4.2 {
				img.SetNRGBA(x, y, led)
			}
		}
	}
	for x := 6; x < 16; x++ {
		for y := 30; y < 34; y++ {
			img.SetNRGBA(x, y, border)
			img.SetNRGBA(sz-1-x, y, border)
		}
	}

	var buf bytes.Buffer
	_ = png.Encode(&buf, img)
	return fyne.NewStaticResource("virtualaux-icon.png", buf.Bytes())
}
