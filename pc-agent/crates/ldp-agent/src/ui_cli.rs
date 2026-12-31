//! Display-update helpers: image preparation and message building for
//! `ldp-agent ui set` and for rules (issue #35).

use anyhow::{bail, Context, Result};
use image::imageops::FilterType;
use ldp_protocol::ui::{
    build_messages, parse_color, ImageFormat, ImagePayload, Target, TargetKind, UiSpec,
    MAX_IMAGE_BYTES,
};
use ldp_protocol::AgentLink;

const MAX_INPUT_BYTES: u64 = 8 * 1024 * 1024;
/// Decoder limits: a small PNG file can declare a gigantic image.
pub const MAX_IMAGE_DIMENSION: u32 = 4096;
pub const MAX_DECODE_ALLOC: u64 = 64 * 1024 * 1024;

/// Decode a PNG with dimension and allocation limits.
fn decode_png(png: &[u8]) -> Result<image::DynamicImage> {
    let mut reader =
        image::ImageReader::with_format(std::io::Cursor::new(png), image::ImageFormat::Png);
    let mut limits = image::Limits::default();
    limits.max_image_width = Some(MAX_IMAGE_DIMENSION);
    limits.max_image_height = Some(MAX_IMAGE_DIMENSION);
    limits.max_alloc = Some(MAX_DECODE_ALLOC);
    reader.limits(limits);
    reader.decode().context("not a valid PNG")
}

/// Decode a PNG (at most 4096x4096), scale/crop it to fill the target size
/// (90x90 key, 60x90 knob slot), flatten transparency onto `bg` and return
/// little-endian RGB565. This is the expensive step: do it once per image
/// (see `Core::push_ui` and the rule image cache), never per connection.
pub fn png_to_rgb565(png: &[u8], target: Target, bg: [u8; 3]) -> Result<Vec<u8>> {
    let (w, h) = target.image_size();
    let img = decode_png(png)?;
    let img = img.resize_to_fill(w, h, FilterType::Lanczos3).to_rgba8();
    let mut out = Vec::with_capacity((w * h * 2) as usize);
    for p in img.pixels() {
        let a = p[3] as u32;
        let mix = |c: u8, b: u8| ((c as u32 * a + b as u32 * (255 - a)) / 255) as u16;
        let (r, g, b) = (mix(p[0], bg[0]), mix(p[1], bg[1]), mix(p[2], bg[2]));
        let v: u16 = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
        out.extend_from_slice(&v.to_le_bytes());
    }
    debug_assert!(out.len() <= MAX_IMAGE_BYTES);
    Ok(out)
}

pub fn read_png_file(path: &std::path::Path) -> Result<Vec<u8>> {
    let meta =
        std::fs::metadata(path).with_context(|| format!("cannot read {}", path.display()))?;
    if meta.len() > MAX_INPUT_BYTES {
        bail!("image file is larger than {MAX_INPUT_BYTES} bytes");
    }
    Ok(std::fs::read(path)?)
}

/// Parse `#rrggbb` or `#rgb`.
pub fn parse_cli_color(s: &str) -> Result<[u8; 3]> {
    if let Some(h) = s.strip_prefix('#') {
        if h.len() == 3 && h.bytes().all(|b| b.is_ascii_hexdigit()) {
            let e: String = h.chars().flat_map(|c| [c, c]).collect();
            return parse_color(&format!("#{e}")).map_err(|e| anyhow::anyhow!("{e}"));
        }
    }
    parse_color(s).map_err(|_| anyhow::anyhow!("color must be #rrggbb or #rgb: {s}"))
}

/// What to show. `image` is already RGB565 for the target size.
pub struct SetArgs<'a> {
    pub target: Target,
    pub label: Option<&'a str>,
    pub fg: Option<[u8; 3]>,
    pub bg: Option<[u8; 3]>,
    pub image: Option<&'a [u8]>,
}

impl crate::handler::UiRequest {
    pub fn set_args(&self) -> SetArgs<'_> {
        SetArgs {
            target: self.target,
            label: self.label.as_deref(),
            fg: self.fg,
            bg: self.bg,
            image: self.image.as_deref(),
        }
    }
}

/// Build the signed `ui` (+ `ui_chunk`) JSON messages. Cheap: hashing,
/// chunking and signing only.
pub fn build_set(
    a: &SetArgs,
    seq: u32,
    ts: u64,
    token: &[u8],
    link: &mut AgentLink,
) -> Result<Vec<String>> {
    let (w, h) = a.target.image_size();
    let spec = UiSpec {
        label: a.label,
        fg: a.fg,
        bg: a.bg,
        image: a.image.map(|bytes| ImagePayload {
            format: ImageFormat::Rgb565,
            w,
            h,
            bytes,
        }),
    };
    build_messages(seq, a.target, &spec, ts, token, link).map_err(|e| anyhow::anyhow!("{e}"))
}

pub fn target_for_key(n: u32) -> Target {
    Target {
        kind: TargetKind::Key,
        id: n,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn png(w: u32, h: u32, px: [u8; 4]) -> Vec<u8> {
        let img = image::RgbaImage::from_pixel(w, h, image::Rgba(px));
        let mut buf = std::io::Cursor::new(Vec::new());
        img.write_to(&mut buf, image::ImageFormat::Png).unwrap();
        buf.into_inner()
    }

    #[test]
    fn resizes_to_target_and_converts() {
        let k = png_to_rgb565(&png(200, 100, [255, 0, 0, 255]), target_for_key(0), [0; 3]).unwrap();
        assert_eq!(k.len(), 90 * 90 * 2);
        assert_eq!(&k[..2], &0xF800u16.to_le_bytes());
        let n = Target {
            kind: TargetKind::Knob,
            id: 0,
        };
        assert_eq!(
            png_to_rgb565(&png(10, 10, [0, 0, 255, 255]), n, [0; 3])
                .unwrap()
                .len(),
            60 * 90 * 2
        );
    }

    #[test]
    fn transparency_is_flattened_on_bg() {
        let k = png_to_rgb565(&png(8, 8, [0, 0, 0, 0]), target_for_key(0), [0, 255, 0]).unwrap();
        assert_eq!(&k[..2], &0x07E0u16.to_le_bytes());
    }

    #[test]
    fn rejects_non_png() {
        assert!(png_to_rgb565(b"GIF89a....", target_for_key(0), [0; 3]).is_err());
        assert!(png_to_rgb565(&[], target_for_key(0), [0; 3]).is_err());
    }

    #[test]
    fn colors() {
        assert_eq!(parse_cli_color("#c00").unwrap(), [0xcc, 0, 0]);
        assert_eq!(parse_cli_color("#00ff7f").unwrap(), [0, 255, 0x7f]);
        assert!(parse_cli_color("red").is_err() && parse_cli_color("#12").is_err());
    }

    #[test]
    fn builds_signed_messages_with_image() {
        let p = png(90, 90, [10, 20, 30, 255]);
        let rgb = png_to_rgb565(&p, target_for_key(3), [0xcc, 0, 0]).unwrap();
        let a = SetArgs {
            target: target_for_key(3),
            label: Some("MUTED"),
            fg: None,
            bg: Some([0xcc, 0, 0]),
            image: Some(&rgb),
        };
        let mut link = AgentLink::new([1; 16]);
        let m = build_set(&a, 1, 1_800_000_000_000, &[1; 32], &mut link).unwrap();
        assert_eq!(
            m.len(),
            1 + (90 * 90 * 2usize).div_ceil(ldp_protocol::ui::CHUNK_BYTES)
        );
        let bad = SetArgs {
            target: target_for_key(99),
            ..a
        };
        assert!(build_set(&bad, 1, 0, &[1; 32], &mut link).is_err());
        // a wrong-sized buffer is refused by the protocol layer
        let short = SetArgs {
            target: target_for_key(3),
            label: None,
            fg: None,
            bg: None,
            image: Some(&rgb[..100]),
        };
        assert!(build_set(&short, 1, 0, &[1; 32], &mut link).is_err());
    }

    #[test]
    fn oversized_dimensions_are_rejected_before_decoding() {
        // 5000x1 is tiny as a PNG but exceeds the width limit
        let wide = png(5000, 1, [1, 2, 3, 255]);
        let e = png_to_rgb565(&wide, target_for_key(0), [0; 3]).unwrap_err();
        assert!(format!("{e:#}").to_lowercase().contains("limit"), "{e:#}");
        let tall = png(1, 4097, [1, 2, 3, 255]);
        assert!(png_to_rgb565(&tall, target_for_key(0), [0; 3]).is_err());
        // exactly at the dimension limit is accepted
        let ok = png(4096, 1, [9, 9, 9, 255]);
        assert!(png_to_rgb565(&ok, target_for_key(0), [0; 3]).is_ok());
    }
}
