use png::{BlendOp, ColorType, Decoder, DisposeOp, Transformations, Unit};
use std::ffi::OsString;
use std::fs::File;
use std::io::BufReader;
use std::os::windows::ffi::OsStringExt;
use std::path::PathBuf;

#[repr(C)]
pub struct ViewexerPngInfo {
    pub width: i32,
    pub height: i32,
    pub source_width: i32,
    pub source_height: i32,
    pub is_downscaled: i32,
    pub bit_depth: i32,
    pub source_channels: i32,
    pub has_alpha: i32,
    pub dpi_x: i32,
    pub dpi_y: i32,
    pub frame_count: i32,
}

pub type ViewexerPngFrameAllocFn =
    Option<unsafe extern "C" fn(*mut std::ffi::c_void, u32, i32, usize) -> *mut u8>;

fn expand_to_rgba(src: &[u8], color_type: ColorType, pixel_count: usize, dst: &mut [u8]) -> bool {
    match color_type {
        ColorType::Rgba => {
            if src.len() < pixel_count * 4 || dst.len() < pixel_count * 4 {
                return false;
            }
            dst[..pixel_count * 4].copy_from_slice(&src[..pixel_count * 4]);
            true
        }
        ColorType::GrayscaleAlpha => {
            if src.len() < pixel_count * 2 || dst.len() < pixel_count * 4 {
                return false;
            }
            for i in 0..pixel_count {
                let g = src[i * 2];
                let a = src[i * 2 + 1];
                let o = i * 4;
                dst[o] = g;
                dst[o + 1] = g;
                dst[o + 2] = g;
                dst[o + 3] = a;
            }
            true
        }
        ColorType::Rgb => {
            if src.len() < pixel_count * 3 || dst.len() < pixel_count * 4 {
                return false;
            }
            for i in 0..pixel_count {
                let o = i * 4;
                let s = i * 3;
                dst[o] = src[s];
                dst[o + 1] = src[s + 1];
                dst[o + 2] = src[s + 2];
                dst[o + 3] = 255;
            }
            true
        }
        ColorType::Grayscale => {
            if src.len() < pixel_count || dst.len() < pixel_count * 4 {
                return false;
            }
            for i in 0..pixel_count {
                let g = src[i];
                let o = i * 4;
                dst[o] = g;
                dst[o + 1] = g;
                dst[o + 2] = g;
                dst[o + 3] = 255;
            }
            true
        }
        _ => false,
    }
}

#[inline]
fn accumulate_row(
    row: &[u8],
    color_type: ColorType,
    src_w: usize,
    x_map: &[u32],
    acc: &mut [u32],
    cnt: &mut [u32],
) {
    match color_type {
        ColorType::Rgba => {
            for sx in 0..src_w {
                let dx = x_map[sx] as usize;
                let s = sx * 4;
                let d = dx * 4;
                acc[d] += row[s] as u32;
                acc[d + 1] += row[s + 1] as u32;
                acc[d + 2] += row[s + 2] as u32;
                acc[d + 3] += row[s + 3] as u32;
                cnt[dx] += 1;
            }
        }
        ColorType::GrayscaleAlpha => {
            for sx in 0..src_w {
                let dx = x_map[sx] as usize;
                let g = row[sx * 2] as u32;
                let a = row[sx * 2 + 1] as u32;
                let d = dx * 4;
                acc[d] += g;
                acc[d + 1] += g;
                acc[d + 2] += g;
                acc[d + 3] += a;
                cnt[dx] += 1;
            }
        }
        ColorType::Rgb => {
            for sx in 0..src_w {
                let dx = x_map[sx] as usize;
                let s = sx * 3;
                let d = dx * 4;
                acc[d] += row[s] as u32;
                acc[d + 1] += row[s + 1] as u32;
                acc[d + 2] += row[s + 2] as u32;
                acc[d + 3] += 255;
                cnt[dx] += 1;
            }
        }
        ColorType::Grayscale => {
            for sx in 0..src_w {
                let dx = x_map[sx] as usize;
                let g = row[sx] as u32;
                let d = dx * 4;
                acc[d] += g;
                acc[d + 1] += g;
                acc[d + 2] += g;
                acc[d + 3] += 255;
                cnt[dx] += 1;
            }
        }
        _ => {}
    }
}

#[inline]
fn flush_accumulated_row(acc: &mut [u32], cnt: &mut [u32], dst_row: &mut [u8], dst_w: usize) {
    for dx in 0..dst_w {
        let c = cnt[dx].max(1);
        let half = c >> 1;
        let d = dx * 4;
        dst_row[d] = ((acc[d] + half) / c) as u8;
        dst_row[d + 1] = ((acc[d + 1] + half) / c) as u8;
        dst_row[d + 2] = ((acc[d + 2] + half) / c) as u8;
        dst_row[d + 3] = ((acc[d + 3] + half) / c) as u8;
        acc[d] = 0;
        acc[d + 1] = 0;
        acc[d + 2] = 0;
        acc[d + 3] = 0;
        cnt[dx] = 0;
    }
}

#[inline]
fn blend_over(dst: &mut [u8], sr: u8, sg: u8, sb: u8, sa: u8) {
    if sa == 0 {
        return;
    }
    if sa == 255 || dst[3] == 0 {
        dst[0] = sr;
        dst[1] = sg;
        dst[2] = sb;
        dst[3] = sa;
        return;
    }
    let sa_u = sa as u32;
    let da_u = dst[3] as u32;
    let inv_sa = 255 - sa_u;
    let out_a = sa_u * 255 + da_u * inv_sa;
    if out_a == 0 {
        dst.copy_from_slice(&[0, 0, 0, 0]);
        return;
    }
    let r = (sr as u32 * sa_u * 255 + dst[0] as u32 * da_u * inv_sa + out_a / 2) / out_a;
    let g = (sg as u32 * sa_u * 255 + dst[1] as u32 * da_u * inv_sa + out_a / 2) / out_a;
    let b = (sb as u32 * sa_u * 255 + dst[2] as u32 * da_u * inv_sa + out_a / 2) / out_a;
    dst[0] = r.min(255) as u8;
    dst[1] = g.min(255) as u8;
    dst[2] = b.min(255) as u8;
    dst[3] = ((out_a + 127) / 255).min(255) as u8;
}

fn decode_impl(
    path: PathBuf,
    max_dim: i32,
    alloc_fn: unsafe extern "C" fn(*mut std::ffi::c_void, u32, i32, usize) -> *mut u8,
    alloc_user: *mut std::ffi::c_void,
    out_info: &mut ViewexerPngInfo,
) -> Option<()> {
    let file = File::open(path).ok()?;
    let mut decoder = Decoder::new(BufReader::with_capacity(64 * 1024, file));
    decoder.set_limits(png::Limits {
        bytes: 1024 * 1024 * 1024,
    });
    decoder.set_transformations(
        Transformations::EXPAND | Transformations::STRIP_16 | Transformations::ALPHA,
    );

    let mut reader = decoder.read_info().ok()?;
    let info = reader.info();
    let width = info.width as usize;
    let height = info.height as usize;
    if width == 0 || height == 0 {
        return None;
    }

    let interlaced = info.interlaced;
    let source_bit_depth = info.bit_depth as i32;
    let (source_channels, has_alpha) = match info.color_type {
        ColorType::Grayscale => (1, if info.trns.is_some() { 1 } else { 0 }),
        ColorType::Rgb => (3, if info.trns.is_some() { 1 } else { 0 }),
        ColorType::Indexed => (4, if info.trns.is_some() { 1 } else { 0 }),
        ColorType::GrayscaleAlpha => (2, 1),
        ColorType::Rgba => (4, 1),
    };

    let (mut dpi_x, mut dpi_y) = (0i32, 0i32);
    if let Some(dims) = info.pixel_dims {
        if dims.unit == Unit::Meter {
            dpi_x = ((dims.xppu as f64) * 0.0254).round() as i32;
            dpi_y = ((dims.yppu as f64) * 0.0254).round() as i32;
        }
    }

    let num_frames = info
        .animation_control()
        .map(|a| a.num_frames)
        .unwrap_or(1)
        .max(1);

    let out_color_type = reader.output_color_type().0;

    // Static PNG path
    if num_frames <= 1 {
        let want_downscale = max_dim > 0 && (width.max(height) > max_dim as usize);

        if want_downscale && !interlaced {
            let scale = (max_dim as f64) / (width.max(height) as f64);
            let dst_w = ((width as f64 * scale).round() as usize).max(1);
            let dst_h = ((height as f64 * scale).round() as usize).max(1);
            let dst_bytes = dst_w.checked_mul(dst_h)?.checked_mul(4)?;

            let dst_ptr = unsafe { alloc_fn(alloc_user, 0, 0, dst_bytes) };
            if dst_ptr.is_null() {
                return None;
            }
            let dst = unsafe { std::slice::from_raw_parts_mut(dst_ptr, dst_bytes) };

            // Precompute source X -> destination X bucket table.
            let mut x_map = Vec::with_capacity(width);
            for sx in 0..width {
                x_map.push(((sx as u64 * dst_w as u64) / width as u64).min((dst_w - 1) as u64) as u32);
            }

            let mut acc = vec![0u32; dst_w * 4];
            let mut cnt = vec![0u32; dst_w];
            let mut cur_dy: usize = 0;

            for sy in 0..height {
                let row = reader.next_row().ok()??;
                let dy = ((sy as u64 * dst_h as u64) / height as u64).min((dst_h - 1) as u64) as usize;
                if dy != cur_dy {
                    let out_off = cur_dy * dst_w * 4;
                    flush_accumulated_row(&mut acc, &mut cnt, &mut dst[out_off..out_off + dst_w * 4], dst_w);
                    cur_dy = dy;
                }
                accumulate_row(row.data(), out_color_type, width, &x_map, &mut acc, &mut cnt);
            }
            let out_off = cur_dy * dst_w * 4;
            flush_accumulated_row(&mut acc, &mut cnt, &mut dst[out_off..out_off + dst_w * 4], dst_w);

            *out_info = ViewexerPngInfo {
                width: dst_w as i32,
                height: dst_h as i32,
                source_width: width as i32,
                source_height: height as i32,
                is_downscaled: 1,
                bit_depth: source_bit_depth,
                source_channels,
                has_alpha,
                dpi_x,
                dpi_y,
                frame_count: 1,
            };
            return Some(());
        }

        let canvas_bytes = width.checked_mul(height)?.checked_mul(4)?;
        let dst_ptr = unsafe { alloc_fn(alloc_user, 0, 0, canvas_bytes) };
        if dst_ptr.is_null() {
            return None;
        }
        let dst = unsafe { std::slice::from_raw_parts_mut(dst_ptr, canvas_bytes) };

        if out_color_type == ColorType::Rgba {
            let frame_info = reader.next_frame(dst).ok()?;
            if frame_info.width as usize != width || frame_info.height as usize != height {
                return None;
            }
        } else {
            let buf_size = reader.output_buffer_size()?;
            let mut tmp = vec![0u8; buf_size];
            let frame_info = reader.next_frame(&mut tmp).ok()?;
            if !expand_to_rgba(&tmp, frame_info.color_type, width * height, dst) {
                return None;
            }
        }

        *out_info = ViewexerPngInfo {
            width: width as i32,
            height: height as i32,
            source_width: width as i32,
            source_height: height as i32,
            is_downscaled: 0,
            bit_depth: source_bit_depth,
            source_channels,
            has_alpha,
            dpi_x,
            dpi_y,
            frame_count: 1,
        };
        return Some(());
    }

    // Animated PNG (APNG) path
    let canvas_bytes = width.checked_mul(height)?.checked_mul(4)?;
    let mut canvas = vec![0u8; canvas_bytes];
    let mut prev_canvas = Vec::new();
    let max_frame_buf = reader.output_buffer_size().unwrap_or(canvas_bytes);
    let mut raw_buf = vec![0u8; max_frame_buf];
    let mut frame_rgba = Vec::new();
    let mut decoded_frames: u32 = 0;

    for f_idx in 0..num_frames {
        let fc = reader.info().frame_control().cloned();
        let frame_info = match reader.next_frame(&mut raw_buf) {
            Ok(fi) => fi,
            Err(_) => break,
        };

        let fw = frame_info.width as usize;
        let fh = frame_info.height as usize;
        let (x_off, y_off, delay_ms, dispose_op, blend_op) = if let Some(fc) = fc {
            let den = if fc.delay_den == 0 { 100u32 } else { fc.delay_den as u32 };
            let ms = ((fc.delay_num as u32 * 1000) / den).max(16) as i32;
            (
                fc.x_offset as usize,
                fc.y_offset as usize,
                ms,
                fc.dispose_op,
                fc.blend_op,
            )
        } else {
            (0, 0, 100, DisposeOp::None, BlendOp::Source)
        };

        if dispose_op == DisposeOp::Previous {
            prev_canvas.clear();
            prev_canvas.extend_from_slice(&canvas);
        }

        let need_rgba = fw * fh * 4;
        if frame_rgba.len() < need_rgba {
            frame_rgba.resize(need_rgba, 0);
        }
        if !expand_to_rgba(&raw_buf, frame_info.color_type, fw * fh, &mut frame_rgba) {
            return None;
        }

        for row in 0..fh {
            let cy = y_off + row;
            if cy >= height {
                break;
            }
            for col in 0..fw {
                let cx = x_off + col;
                if cx >= width {
                    break;
                }
                let si = (row * fw + col) * 4;
                let di = (cy * width + cx) * 4;
                if blend_op == BlendOp::Source {
                    canvas[di..di + 4].copy_from_slice(&frame_rgba[si..si + 4]);
                } else {
                    blend_over(
                        &mut canvas[di..di + 4],
                        frame_rgba[si],
                        frame_rgba[si + 1],
                        frame_rgba[si + 2],
                        frame_rgba[si + 3],
                    );
                }
            }
        }

        let dst_ptr = unsafe { alloc_fn(alloc_user, f_idx, delay_ms, canvas_bytes) };
        if dst_ptr.is_null() {
            return None;
        }
        let dst = unsafe { std::slice::from_raw_parts_mut(dst_ptr, canvas_bytes) };
        dst.copy_from_slice(&canvas);
        decoded_frames += 1;

        match dispose_op {
            DisposeOp::None => {}
            DisposeOp::Background => {
                for row in 0..fh {
                    let cy = y_off + row;
                    if cy >= height {
                        break;
                    }
                    let start = (cy * width + x_off.min(width)) * 4;
                    let end = (cy * width + (x_off + fw).min(width)) * 4;
                    if start < end {
                        canvas[start..end].fill(0);
                    }
                }
            }
            DisposeOp::Previous => {
                canvas.copy_from_slice(&prev_canvas);
            }
        }
    }

    if decoded_frames == 0 {
        return None;
    }

    *out_info = ViewexerPngInfo {
        width: width as i32,
        height: height as i32,
        source_width: width as i32,
        source_height: height as i32,
        is_downscaled: 0,
        bit_depth: source_bit_depth,
        source_channels,
        has_alpha,
        dpi_x,
        dpi_y,
        frame_count: decoded_frames as i32,
    };
    Some(())
}

#[no_mangle]
pub unsafe extern "C" fn viewexer_png_decode_file_w(
    path_utf16: *const u16,
    path_len: usize,
    max_dim: i32,
    alloc_fn: ViewexerPngFrameAllocFn,
    alloc_user: *mut std::ffi::c_void,
    out_info: *mut ViewexerPngInfo,
) -> i32 {
    if path_utf16.is_null() || path_len == 0 || out_info.is_null() {
        return 0;
    }
    let Some(alloc_fn) = alloc_fn else {
        return 0;
    };
    let slice = std::slice::from_raw_parts(path_utf16, path_len);
    let path = PathBuf::from(OsString::from_wide(slice));
    let out = &mut *out_info;
    match std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        decode_impl(path, max_dim, alloc_fn, alloc_user, out)
    })) {
        Ok(Some(())) => 1,
        _ => 0,
    }
}
