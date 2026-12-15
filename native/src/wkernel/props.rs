//! Android Bionic `prop_area` binary builder for `/dev/__properties__` (`ContextsPreSplit`).

const PROP_AREA_MAGIC: u32 = 0x504f_5250; // "PROP"
const PROP_AREA_VERSION: u32 = 0xfc6e_d0ab;
const PROP_AREA_HEADER: usize = 128;
const PROP_AREA_SIZE: usize = 128 * 1024;
const PROP_VALUE_MAX: usize = 92;

fn align4(n: usize) -> usize {
    (n + 3) & !3
}

/// Compares property name segments using bionic's `(len, bytes)` total order.
fn cmp_seg(a: &[u8], b: &[u8]) -> std::cmp::Ordering {
    a.len().cmp(&b.len()).then_with(|| a.cmp(b))
}

pub struct PropAreaBuilder {
    buf: Vec<u8>,
    bytes_used: usize,
}

impl PropAreaBuilder {
    pub fn new() -> Self {
        let mut buf = vec![0u8; PROP_AREA_SIZE];
        // Reserve root `prop_bt` at data offset 0 (size = align4(20 + 1) = 24).
        let bytes_used = 24usize;
        Self::write_u32_at(&mut buf, 0x00, bytes_used as u32);
        Self::write_u32_at(&mut buf, 0x04, 0);
        Self::write_u32_at(&mut buf, 0x08, PROP_AREA_MAGIC);
        Self::write_u32_at(&mut buf, 0x0c, PROP_AREA_VERSION);
        Self { buf, bytes_used }
    }

    fn write_u32_at(buf: &mut [u8], off: usize, v: u32) {
        buf[off..off + 4].copy_from_slice(&v.to_le_bytes());
    }

    fn read_u32(&self, off: usize) -> u32 {
        u32::from_le_bytes(self.buf[off..off + 4].try_into().unwrap())
    }

    fn alloc(&mut self, size: usize) -> Option<u32> {
        let sz = align4(size);
        if PROP_AREA_HEADER + self.bytes_used + sz > self.buf.len() {
            return None;
        }
        let data_off = self.bytes_used as u32;
        self.bytes_used += sz;
        Self::write_u32_at(&mut self.buf, 0x00, self.bytes_used as u32);
        Some(data_off)
    }

    fn alloc_bt(&mut self, seg: &[u8]) -> Option<u32> {
        let off = self.alloc(20 + seg.len() + 1)?;
        let abs = PROP_AREA_HEADER + off as usize;
        Self::write_u32_at(&mut self.buf, abs, seg.len() as u32);
        Self::write_u32_at(&mut self.buf, abs + 4, 0);
        Self::write_u32_at(&mut self.buf, abs + 8, 0);
        Self::write_u32_at(&mut self.buf, abs + 12, 0);
        Self::write_u32_at(&mut self.buf, abs + 16, 0);
        self.buf[abs + 20..abs + 20 + seg.len()].copy_from_slice(seg);
        self.buf[abs + 20 + seg.len()] = 0;
        Some(off)
    }

    fn alloc_prop_info(&mut self, name: &str, value: &str) -> Option<u32> {
        let val_bytes = value.as_bytes();
        let vlen = val_bytes.len().min(PROP_VALUE_MAX - 1);
        let name_bytes = name.as_bytes();
        let off = self.alloc(4 + PROP_VALUE_MAX + name_bytes.len() + 1)?;
        let abs = PROP_AREA_HEADER + off as usize;
        let serial = (vlen as u32) << 24;
        Self::write_u32_at(&mut self.buf, abs, serial);
        self.buf[abs + 4..abs + 4 + vlen].copy_from_slice(&val_bytes[..vlen]);
        self.buf[abs + 4 + vlen] = 0;
        self.buf[abs + 96..abs + 96 + name_bytes.len()].copy_from_slice(name_bytes);
        self.buf[abs + 96 + name_bytes.len()] = 0;
        Some(off)
    }

    fn bt_name(&self, bt_data_off: u32) -> &[u8] {
        let abs = PROP_AREA_HEADER + bt_data_off as usize;
        let nlen = self.read_u32(abs) as usize;
        &self.buf[abs + 20..abs + 20 + nlen]
    }

    /// Inserts or updates a property key/value inside the binary trie + BST structure.
    pub fn set(&mut self, name: &str, value: &str) -> bool {
        if name.is_empty() {
            return false;
        }
        let mut parent_bt: u32 = 0; // root prop_bt at data offset 0
        for seg_str in name.split('.') {
            let seg = seg_str.as_bytes();
            let first_child = self.read_u32(PROP_AREA_HEADER + parent_bt as usize + 16);
            if first_child == 0 {
                let Some(new_node) = self.alloc_bt(seg) else {
                    return false;
                };
                Self::write_u32_at(&mut self.buf, PROP_AREA_HEADER + parent_bt as usize + 16, new_node);
                parent_bt = new_node;
                continue;
            }
            let mut cur = first_child;
            loop {
                let ord = cmp_seg(seg, self.bt_name(cur));
                match ord {
                    std::cmp::Ordering::Equal => {
                        parent_bt = cur;
                        break;
                    }
                    std::cmp::Ordering::Less => {
                        let left = self.read_u32(PROP_AREA_HEADER + cur as usize + 8);
                        if left == 0 {
                            let Some(new_node) = self.alloc_bt(seg) else {
                                return false;
                            };
                            Self::write_u32_at(&mut self.buf, PROP_AREA_HEADER + cur as usize + 8, new_node);
                            parent_bt = new_node;
                            break;
                        }
                        cur = left;
                    }
                    std::cmp::Ordering::Greater => {
                        let right = self.read_u32(PROP_AREA_HEADER + cur as usize + 12);
                        if right == 0 {
                            let Some(new_node) = self.alloc_bt(seg) else {
                                return false;
                            };
                            Self::write_u32_at(&mut self.buf, PROP_AREA_HEADER + cur as usize + 12, new_node);
                            parent_bt = new_node;
                            break;
                        }
                        cur = right;
                    }
                }
            }
        }

        let prop_field_abs = PROP_AREA_HEADER + parent_bt as usize + 4;
        let existing = self.read_u32(prop_field_abs);
        if existing != 0 {
            let abs = PROP_AREA_HEADER + existing as usize;
            let val_bytes = value.as_bytes();
            let vlen = val_bytes.len().min(PROP_VALUE_MAX - 1);
            Self::write_u32_at(&mut self.buf, abs, (vlen as u32) << 24);
            self.buf[abs + 4..abs + 4 + PROP_VALUE_MAX].fill(0);
            self.buf[abs + 4..abs + 4 + vlen].copy_from_slice(&val_bytes[..vlen]);
            return true;
        }
        let Some(info_off) = self.alloc_prop_info(name, value) else {
            return false;
        };
        Self::write_u32_at(&mut self.buf, prop_field_abs, info_off);
        true
    }

    /// Lookups a property key directly from the serialized buffer (used in tests).
    pub fn get(&self, name: &str) -> Option<String> {
        let mut cur_parent: u32 = 0;
        for seg_str in name.split('.') {
            let seg = seg_str.as_bytes();
            let mut node = self.read_u32(PROP_AREA_HEADER + cur_parent as usize + 16);
            loop {
                if node == 0 {
                    return None;
                }
                match cmp_seg(seg, self.bt_name(node)) {
                    std::cmp::Ordering::Equal => {
                        cur_parent = node;
                        break;
                    }
                    std::cmp::Ordering::Less => {
                        node = self.read_u32(PROP_AREA_HEADER + node as usize + 8);
                    }
                    std::cmp::Ordering::Greater => {
                        node = self.read_u32(PROP_AREA_HEADER + node as usize + 12);
                    }
                }
            }
        }
        let info_off = self.read_u32(PROP_AREA_HEADER + cur_parent as usize + 4);
        if info_off == 0 {
            return None;
        }
        let abs = PROP_AREA_HEADER + info_off as usize;
        let serial = self.read_u32(abs);
        let len = (serial >> 24) as usize;
        Some(String::from_utf8_lossy(&self.buf[abs + 4..abs + 4 + len]).into_owned())
    }

    pub fn into_bytes(self) -> Vec<u8> {
        self.buf
    }
}

pub fn build_default_prop_area() -> Vec<u8> {
    let mut b = PropAreaBuilder::new();
    let defaults = [
        ("ro.product.cpu.abi", "arm64-v8a"),
        ("ro.product.cpu.abilist", "arm64-v8a"),
        ("ro.product.cpu.abilist64", "arm64-v8a"),
        ("ro.product.cpu.abilist32", ""),
        ("ro.build.version.sdk", "30"),
        ("ro.build.version.release", "11"),
        ("ro.build.version.release_or_codename", "11"),
        ("ro.build.version.codename", "REL"),
        ("ro.build.version.all_codenames", "REL"),
        ("ro.build.version.base_os", ""),
        ("ro.build.version.incremental", "eng.wkernel"),
        ("ro.build.version.preview_sdk", "0"),
        ("ro.build.version.preview_sdk_fingerprint", "REL"),
        ("ro.build.version.min_supported_target_sdk", "23"),
        ("ro.build.version.security_patch", "2021-10-05"),
        ("ro.build.id", "RQ3A.211001.001"),
        ("ro.build.display.id", "RQ3A.211001.001"),
        ("ro.build.user", "android-build"),
        ("ro.build.host", "abfarm-us-west1-c-0042"),
        ("ro.build.date.utc", "1630000000"),
        ("ro.build.type", "user"),
        ("ro.build.tags", "release-keys"),
        ("ro.secure", "1"),
        ("ro.debuggable", "0"),
        ("ro.adb.secure", "1"),
        ("ro.boot.verifiedbootstate", "green"),
        ("ro.boot.flash.locked", "1"),
        (
            "ro.build.fingerprint",
            "google/redfin/redfin:11/RQ3A.211001.001/7641976:user/release-keys",
        ),
        (
            "ro.system.build.fingerprint",
            "google/redfin/redfin:11/RQ3A.211001.001/7641976:user/release-keys",
        ),
        (
            "ro.vendor.build.fingerprint",
            "google/redfin/redfin:11/RQ3A.211001.001/7641976:user/release-keys",
        ),
        (
            "ro.bootimage.build.fingerprint",
            "google/redfin/redfin:11/RQ3A.211001.001/7641976:user/release-keys",
        ),
        ("ro.product.model", "Pixel 5"),
        ("ro.product.brand", "google"),
        ("ro.product.manufacturer", "Google"),
        ("ro.product.device", "redfin"),
        ("ro.product.board", "redfin"),
        ("ro.product.name", "redfin"),
        ("ro.product.first_api_level", "30"),
        ("ro.bootloader", "r3-0.3-7357584"),
        ("ro.hardware", "redfin"),
        ("ro.hardware.egl", "wkernel"),
        ("ro.opengles.version", "196608"),
        ("hwservicemanager.ready", "true"),
        ("ro.sf.lcd_density", "240"),
        ("debug.choreographer.vsync", "false"),
        ("ro.config.avoid_gfx_accel", "true"),
        ("sys.boot_completed", "1"),
        ("ro.dalvik.vm.native.bridge", "0"),
        ("dalvik.vm.isa.arm64.variant", "generic"),
        ("dalvik.vm.isa.arm64.features", "default"),
        ("dalvik.vm.heapstartsize", "8m"),
        ("dalvik.vm.heapgrowthlimit", "192m"),
        ("dalvik.vm.heapsize", "256m"),
        ("dalvik.vm.heaptargetutilization", "0.75"),
        ("dalvik.vm.heapminfree", "512k"),
        ("dalvik.vm.heapmaxfree", "8m"),
        ("dalvik.vm.usejit", "true"),
        ("dalvik.vm.usejitprofiles", "false"),
        ("persist.sys.timezone", "UTC"),
        ("persist.sys.locale", "en-US"),
        ("debug.atrace.tags.enableflags", "0"),
    ];
    for (k, v) in defaults {
        let ok = b.set(k, v);
        debug_assert!(ok, "failed to insert default property {k}");
    }
    b.into_bytes()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn default_prop_area_validates_header_and_lookups() {
        let mut b = PropAreaBuilder::new();
        assert!(b.set("ro.build.version.sdk", "30"));
        assert!(b.set("ro.product.cpu.abilist64", "arm64-v8a"));
        assert!(b.set("ro.product.cpu.abilist32", ""));
        assert!(b.set("dalvik.vm.usejit", "true"));
        assert!(b.set("ro.build.version.sdk", "31"));

        assert_eq!(b.get("ro.build.version.sdk").as_deref(), Some("31"));
        assert_eq!(b.get("ro.product.cpu.abilist64").as_deref(), Some("arm64-v8a"));
        assert_eq!(b.get("ro.product.cpu.abilist32").as_deref(), Some(""));
        assert_eq!(b.get("dalvik.vm.usejit").as_deref(), Some("true"));
        assert_eq!(b.get("ro.missing"), None);

        let raw = build_default_prop_area();
        assert_eq!(raw.len(), PROP_AREA_SIZE);
        assert_eq!(u32::from_le_bytes(raw[8..12].try_into().unwrap()), PROP_AREA_MAGIC);
        assert_eq!(u32::from_le_bytes(raw[12..16].try_into().unwrap()), PROP_AREA_VERSION);
    }
}
