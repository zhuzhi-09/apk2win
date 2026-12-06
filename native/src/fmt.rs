//! printf-family formatting for HLE libc functions.

use crate::args::ArgSrc;
use crate::cpu::{Cpu, Result};

struct Spec {
    left: bool,
    plus: bool,
    space: bool,
    alt: bool,
    zero: bool,
    width: usize,
    precision: Option<usize>,
}

pub fn format(cpu: &dyn Cpu, fmt: &[u8], args: &mut ArgSrc) -> Result<Vec<u8>> {
    let mut out = Vec::with_capacity(fmt.len() + 16);
    let mut i = 0;
    while i < fmt.len() {
        let c = fmt[i];
        i += 1;
        if c != b'%' {
            out.push(c);
            continue;
        }
        let mut s = Spec { left: false, plus: false, space: false, alt: false, zero: false, width: 0, precision: None };
        while i < fmt.len() {
            match fmt[i] {
                b'-' => s.left = true,
                b'+' => s.plus = true,
                b' ' => s.space = true,
                b'#' => s.alt = true,
                b'0' => s.zero = true,
                _ => break,
            }
            i += 1;
        }
        if i < fmt.len() && fmt[i] == b'*' {
            i += 1;
            let w = args.next_int(cpu)? as i32;
            if w < 0 {
                s.left = true;
            }
            s.width = w.unsigned_abs() as usize;
        } else {
            while i < fmt.len() && fmt[i].is_ascii_digit() {
                s.width = s.width * 10 + (fmt[i] - b'0') as usize;
                i += 1;
            }
        }
        if i < fmt.len() && fmt[i] == b'.' {
            i += 1;
            if i < fmt.len() && fmt[i] == b'*' {
                i += 1;
                let p = args.next_int(cpu)? as i32;
                s.precision = if p < 0 { None } else { Some(p as usize) };
            } else {
                let mut p = 0;
                while i < fmt.len() && fmt[i].is_ascii_digit() {
                    p = p * 10 + (fmt[i] - b'0') as usize;
                    i += 1;
                }
                s.precision = Some(p);
            }
        }
        // Length modifier: 0 = int, 1 = char, 2 = short, 8 = 64-bit.
        let mut len = 4;
        while i < fmt.len() {
            match fmt[i] {
                b'h' => len = if len == 2 { 1 } else { 2 },
                b'l' | b'z' | b'j' | b't' | b'q' | b'L' => len = 8,
                _ => break,
            }
            i += 1;
        }
        let Some(&conv) = fmt.get(i) else { break };
        i += 1;
        match conv {
            b'%' => out.push(b'%'),
            b'd' | b'i' => {
                let raw = args.next_int(cpu)?;
                let v: i64 = match len {
                    1 => raw as i8 as i64,
                    2 => raw as i16 as i64,
                    4 => raw as i32 as i64,
                    _ => raw as i64,
                };
                let sign = if v < 0 { "-" } else if s.plus { "+" } else if s.space { " " } else { "" };
                let digits = with_precision(v.unsigned_abs().to_string(), &s);
                pad_number(&mut out, sign, &digits, &s);
            }
            b'u' | b'x' | b'X' | b'o' => {
                let raw = args.next_int(cpu)?;
                let v: u64 = match len {
                    1 => raw as u8 as u64,
                    2 => raw as u16 as u64,
                    4 => raw as u32 as u64,
                    _ => raw,
                };
                let digits = match conv {
                    b'u' => v.to_string(),
                    b'x' => format!("{v:x}"),
                    b'X' => format!("{v:X}"),
                    _ => format!("{v:o}"),
                };
                let prefix = match (s.alt && v != 0, conv) {
                    (true, b'x') => "0x",
                    (true, b'X') => "0X",
                    (true, b'o') => "0",
                    _ => "",
                };
                let digits = with_precision(digits, &s);
                pad_number(&mut out, prefix, &digits, &s);
            }
            b'p' => {
                let v = args.next_int(cpu)?;
                pad_number(&mut out, "0x", &format!("{v:x}"), &s);
            }
            b'c' => {
                let v = args.next_int(cpu)? as u8;
                pad(&mut out, &[v], &s);
            }
            b's' => {
                let p = args.next_int(cpu)?;
                let mut text = if p == 0 { b"(null)".to_vec() } else { cpu.read_cstr(p)? };
                if let Some(n) = s.precision {
                    text.truncate(n);
                }
                pad(&mut out, &text, &s);
            }
            b'f' | b'F' | b'e' | b'E' | b'g' | b'G' | b'a' | b'A' => {
                let v = f64::from_bits(args.next_double(cpu)?);
                let text = format_float(v, conv, &s);
                let (sign, body) = match text.strip_prefix('-') {
                    Some(b) => ("-", b.to_string()),
                    None => (if s.plus { "+" } else if s.space { " " } else { "" }, text),
                };
                if v.is_finite() {
                    pad_number(&mut out, sign, &body, &s);
                } else {
                    let mut t = sign.as_bytes().to_vec();
                    t.extend_from_slice(body.as_bytes());
                    pad(&mut out, &t, &s);
                }
            }
            b'n' => {
                let _ = args.next_int(cpu)?;
            }
            other => {
                out.push(b'%');
                out.push(other);
            }
        }
    }
    Ok(out)
}

fn with_precision(digits: String, s: &Spec) -> String {
    match s.precision {
        Some(0) if digits == "0" => String::new(),
        Some(p) if digits.len() < p => format!("{}{}", "0".repeat(p - digits.len()), digits),
        _ => digits,
    }
}

fn pad(out: &mut Vec<u8>, text: &[u8], s: &Spec) {
    let fill = s.width.saturating_sub(text.len());
    if !s.left {
        out.extend(std::iter::repeat(b' ').take(fill));
    }
    out.extend_from_slice(text);
    if s.left {
        out.extend(std::iter::repeat(b' ').take(fill));
    }
}

fn pad_number(out: &mut Vec<u8>, prefix: &str, digits: &str, s: &Spec) {
    let len = prefix.len() + digits.len();
    let fill = s.width.saturating_sub(len);
    if s.left {
        out.extend_from_slice(prefix.as_bytes());
        out.extend_from_slice(digits.as_bytes());
        out.extend(std::iter::repeat(b' ').take(fill));
    } else if s.zero && s.precision.is_none() {
        out.extend_from_slice(prefix.as_bytes());
        out.extend(std::iter::repeat(b'0').take(fill));
        out.extend_from_slice(digits.as_bytes());
    } else {
        out.extend(std::iter::repeat(b' ').take(fill));
        out.extend_from_slice(prefix.as_bytes());
        out.extend_from_slice(digits.as_bytes());
    }
}

fn format_float(v: f64, conv: u8, s: &Spec) -> String {
    let upper = conv.is_ascii_uppercase();
    if v.is_nan() {
        return if upper { "NAN".into() } else { "nan".into() };
    }
    if v.is_infinite() {
        let t = if v < 0.0 { "-inf" } else { "inf" };
        return if upper { t.to_uppercase() } else { t.into() };
    }
    let p = s.precision.unwrap_or(6);
    let text = match conv.to_ascii_lowercase() {
        b'f' => format!("{v:.p$}"),
        b'e' => exp_form(v, p),
        b'a' => format!("{v:e}"),
        _ => {
            // %g: precision is significant digits; pick %e or %f by the exponent.
            let p = if p == 0 { 1 } else { p };
            let exp = if v == 0.0 { 0 } else { v.abs().log10().floor() as i32 };
            let mut t = if exp < -4 || exp >= p as i32 {
                exp_form(v, p - 1)
            } else {
                format!("{v:.*}", (p as i32 - 1 - exp).max(0) as usize)
            };
            if !s.alt {
                t = strip_zeros(t);
            }
            t
        }
    };
    if upper { text.to_uppercase() } else { text }
}

/// C-style exponent form: 1.500000e+03.
fn exp_form(v: f64, p: usize) -> String {
    let t = format!("{v:.p$e}");
    let (mant, exp) = t.split_once('e').unwrap_or((&t, "0"));
    let e: i32 = exp.parse().unwrap_or(0);
    format!("{mant}e{}{:02}", if e < 0 { '-' } else { '+' }, e.abs())
}

fn strip_zeros(t: String) -> String {
    let (mant, exp) = match t.find('e') {
        Some(i) => (t[..i].to_string(), t[i..].to_string()),
        None => (t.clone(), String::new()),
    };
    let mant = if mant.contains('.') { mant.trim_end_matches('0').trim_end_matches('.').to_string() } else { mant };
    mant + &exp
}
