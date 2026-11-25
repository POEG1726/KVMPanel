use std::{
    fs::File,
    io::{self, Write},
};

const USB_DESCRIPTORS_V2: u32 = 3;
const USB_STRINGS: u32 = 2;
const HAS_FS_DESC: u32 = 1;
const HAS_HS_DESC: u32 = 2;
const HAS_MS_OS_DESC: u32 = 8;
const USB_IFACE: &[u8] = &[9, 4, 0, 0, 2, 0xff, 0, 0, 1];
const GUID_PROPERTY: &[u8] = b"DeviceInterfaceGUID\0";
const INTERFACE_GUID: &[u8] = b"{4F9B0C8D-31E4-4AF6-8B32-1BE341CF3F7E}\0";

fn append_u16(descriptor: &mut Vec<u8>, value: u16) {
    descriptor.extend(value.to_le_bytes());
}

fn append_u32(descriptor: &mut Vec<u8>, value: u32) {
    descriptor.extend(value.to_le_bytes());
}

fn append_ms_header(descriptor: &mut Vec<u8>, index: u16, payload_len: usize) {
    descriptor.push(0); // FunctionFS interface number.
    append_u32(descriptor, (11 + payload_len) as u32);
    append_u16(descriptor, 0x0100); // Microsoft OS descriptor 1.0.
    append_u16(descriptor, index);
    append_u16(descriptor, 1); // One function or property entry.
}

fn descriptors() -> Vec<u8> {
    let mut descriptor = Vec::new();
    append_u32(&mut descriptor, USB_DESCRIPTORS_V2);
    append_u32(&mut descriptor, 0);
    append_u32(&mut descriptor, HAS_FS_DESC | HAS_HS_DESC | HAS_MS_OS_DESC);
    append_u32(&mut descriptor, 3); // Interface, OUT, IN at full speed.
    append_u32(&mut descriptor, 3); // Interface, OUT, IN at high speed.
    append_u32(&mut descriptor, 2); // Extended compatibility and properties.

    for packet_size in [64, 512] {
        descriptor.extend(USB_IFACE);
        // Descriptor order creates FunctionFS ep1 OUT and ep2 IN.
        for address in [0x01, 0x81] {
            descriptor.extend([7, 5, address, 2]); // Bulk endpoint.
            append_u16(&mut descriptor, packet_size);
            descriptor.push(0);
        }
    }

    append_ms_header(&mut descriptor, 4, 24);
    descriptor.extend([0, 1]); // First interface and reserved byte.
    descriptor.extend(b"WINUSB\0\0");
    descriptor.extend([0; 14]); // No subcompatible ID.

    // FunctionFS takes UTF-8 with NUL terminators and emits UTF-16 to
    // the host. Microsoft OS 1.0 uses a singular REG_SZ GUID property.
    let property_len = 14 + GUID_PROPERTY.len() + INTERFACE_GUID.len();
    append_ms_header(&mut descriptor, 5, property_len);
    append_u32(&mut descriptor, property_len as u32);
    append_u32(&mut descriptor, 1); // REG_SZ.
    append_u16(&mut descriptor, GUID_PROPERTY.len() as u16);
    descriptor.extend(GUID_PROPERTY);
    append_u32(&mut descriptor, INTERFACE_GUID.len() as u32);
    descriptor.extend(INTERFACE_GUID);

    let length = descriptor.len() as u32;
    descriptor[4..8].copy_from_slice(&length.to_le_bytes());
    descriptor
}

fn strings() -> Vec<u8> {
    const INTERFACE: &[u8] = b"KVMPanel USB Update\0";
    let mut strings = Vec::new();
    append_u32(&mut strings, USB_STRINGS);
    append_u32(&mut strings, (18 + INTERFACE.len()) as u32);
    append_u32(&mut strings, 1); // One string.
    append_u32(&mut strings, 1); // One language.
    append_u16(&mut strings, 0x0409);
    strings.extend(INTERFACE);
    strings
}

pub(super) fn write_descriptors(ep0: &mut File) -> io::Result<()> {
    for packet in [descriptors(), strings()] {
        // FunctionFS consumes each descriptor table in a single ep0 write.
        if ep0.write(&packet)? != packet.len() {
            return Err(io::Error::new(
                io::ErrorKind::WriteZero,
                "short FunctionFS descriptor write",
            ));
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn declares_full_and_high_speed_bulk_and_winusb_properties() {
        let bytes = descriptors();
        let u32_at = |i| u32::from_le_bytes(bytes[i..i + 4].try_into().unwrap());
        let u16_at = |i| u16::from_le_bytes(bytes[i..i + 2].try_into().unwrap());
        assert_eq!(
            (u32_at(0), u32_at(4), u32_at(8)),
            (3, bytes.len() as u32, 11)
        );
        assert_eq!((u32_at(12), u32_at(16), u32_at(20)), (3, 3, 2));
        for (i, packet_size) in [(24, 64), (47, 512)] {
            assert_eq!(&bytes[i..i + 9], USB_IFACE);
            assert_eq!(&bytes[i + 9..i + 13], &[7, 5, 0x01, 2]);
            assert_eq!(u16_at(i + 13), packet_size);
            assert_eq!(&bytes[i + 16..i + 20], &[7, 5, 0x81, 2]);
            assert_eq!(u16_at(i + 20), packet_size);
        }
        let os = 70;
        assert_eq!(
            (u32_at(os + 1), u16_at(os + 5), u16_at(os + 7)),
            (35, 0x0100, 4)
        );
        assert_eq!(&bytes[os + 13..os + 21], b"WINUSB\0\0");
        let properties = os + 35;
        assert_eq!(u16_at(properties + 7), 5);
        assert_eq!(u32_at(properties + 15), 1);
        assert_eq!(u16_at(properties + 19) as usize, GUID_PROPERTY.len());
        assert_eq!(
            &bytes[properties + 21..properties + 21 + GUID_PROPERTY.len()],
            GUID_PROPERTY
        );
        assert_eq!(&bytes[bytes.len() - INTERFACE_GUID.len()..], INTERFACE_GUID);
        let strings = strings();
        assert_eq!(strings[4] as usize, strings.len());
        assert_eq!(&strings[16..18], &[0x09, 0x04]);
    }
}
