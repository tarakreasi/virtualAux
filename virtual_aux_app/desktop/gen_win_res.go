//go:build ignore

package main

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"image"
	"image/color"
	"image/png"
	"math"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

func normalizeWinVersion(raw string) string {
	raw = strings.TrimPrefix(strings.TrimSpace(raw), "v")
	if raw == "" {
		return "1.0.0.0"
	}
	parts := strings.Split(raw, ".")
	nums := []string{"0", "0", "0", "0"}
	valid := false
	for i := 0; i < len(parts) && i < 4; i++ {
		p := strings.TrimSpace(parts[i])
		if n, err := strconv.Atoi(p); err == nil && n >= 0 && n <= 65535 {
			nums[i] = strconv.Itoa(n)
			valid = true
		} else {
			break
		}
	}
	if !valid {
		return "1.0.0.0"
	}
	return strings.Join(nums, ".")
}

func makeIconPNG(sz int) ([]byte, error) {
	img := image.NewNRGBA(image.Rect(0, 0, sz, sz))
	bg := color.NRGBA{R: 15, G: 23, B: 42, A: 255}
	border := color.NRGBA{R: 47, G: 129, B: 247, A: 255}
	barHeights := [5]float64{16, 30, 40, 26, 18}
	barColors := [5]color.NRGBA{
		{R: 56, G: 189, B: 248, A: 255},
		{R: 47, G: 129, B: 247, A: 255},
		{R: 34, G: 197, B: 94, A: 255},
		{R: 47, G: 129, B: 247, A: 255},
		{R: 56, G: 189, B: 248, A: 255},
	}

	scale := float64(sz) / 64.0
	rad := 14.0 * scale
	bw := math.Max(1.5, 2.2*scale)

	for y := 0; y < sz; y++ {
		fy := float64(y)
		for x := 0; x < sz; x++ {
			fx := float64(x)
			dx := math.Max(0, math.Max(rad-fx, fx-(float64(sz-1)-rad)))
			dy := math.Max(0, math.Max(rad-fy, fy-(float64(sz-1)-rad)))
			dist := math.Hypot(dx, dy)
			px := color.NRGBA{R: 0, G: 0, B: 0, A: 0}
			if dist <= rad {
				if dist >= rad-bw || fx < bw || fx >= float64(sz)-bw || fy < bw || fy >= float64(sz)-bw {
					px = border
				} else {
					px = bg
					for bi, bh := range barHeights {
						x0 := float64(12+bi*9) * scale
						x1 := x0 + 5*scale
						y0 := (64 - bh) * 0.5 * scale
						y1 := y0 + bh*scale
						if fx >= x0 && fx < x1 && fy >= y0 && fy < y1 {
							px = barColors[bi]
							break
						}
					}
				}
			}
			img.SetNRGBA(x, y, px)
		}
	}

	var buf bytes.Buffer
	if err := png.Encode(&buf, img); err != nil {
		return nil, err
	}
	return buf.Bytes(), nil
}

func buildICO(sizes []int) ([]byte, error) {
	pngs := make([][]byte, len(sizes))
	for i, s := range sizes {
		data, err := makeIconPNG(s)
		if err != nil {
			return nil, fmt.Errorf("encode %dx%d PNG: %w", s, s, err)
		}
		pngs[i] = data
	}

	var out bytes.Buffer
	_ = binary.Write(&out, binary.LittleEndian, struct {
		Reserved uint16
		Type     uint16
		Count    uint16
	}{Reserved: 0, Type: 1, Count: uint16(len(sizes))})

	offset := uint32(6 + 16*len(sizes))
	for i, s := range sizes {
		dim := byte(s)
		if s >= 256 {
			dim = 0
		}
		size32 := uint32(len(pngs[i]))
		_ = binary.Write(&out, binary.LittleEndian, struct {
			Width    byte
			Height   byte
			Colors   byte
			Reserved byte
			Planes   uint16
			BitCount uint16
			Bytes    uint32
			Offset   uint32
		}{
			Width:    dim,
			Height:   dim,
			Planes:   1,
			BitCount: 32,
			Bytes:    size32,
			Offset:   offset,
		})
		offset += size32
	}
	for _, data := range pngs {
		out.Write(data)
	}
	return out.Bytes(), nil
}

func main() {
	outDir := filepath.Join("build", "win-res")
	if err := os.MkdirAll(outDir, 0o755); err != nil {
		fmt.Fprintf(os.Stderr, "mkdir %s: %v\n", outDir, err)
		os.Exit(1)
	}

	ico, err := buildICO([]int{16, 32, 48, 64})
	if err != nil {
		fmt.Fprintf(os.Stderr, "generate icon: %v\n", err)
		os.Exit(1)
	}

	winVersion := normalizeWinVersion(os.Getenv("VAUX_VERSION"))
	manifest := fmt.Sprintf(`<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <assemblyIdentity version="%s" processorArchitecture="amd64" name="TaraKreasi.VirtualAUX" type="win32"/>
  <description>Virtual AUX - Open Source LAN Audio Extension</description>
  <application xmlns="urn:schemas-microsoft-com:asm.v3">
    <windowsSettings>
      <dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true/pm</dpiAware>
      <dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2</dpiAwareness>
    </windowsSettings>
  </application>
</assembly>
`, winVersion)
	rc := "1 ICON \"virtualaux.ico\"\n1 24 \"virtualaux.manifest\"\n"

	files := map[string][]byte{
		"virtualaux.ico":      ico,
		"virtualaux.manifest": []byte(manifest),
		"virtualaux.rc":       []byte(rc),
	}
	for name, content := range files {
		p := filepath.Join(outDir, name)
		if err := os.WriteFile(p, content, 0o644); err != nil {
			fmt.Fprintf(os.Stderr, "write %s: %v\n", p, err)
			os.Exit(1)
		}
	}
}
