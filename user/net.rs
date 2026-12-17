//! net: shows the network card and the address DHCP gave this computer.
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(_: Args) -> i32 {
    let info = net_info();
    if !info.card {
        print("No network card found. QEMU needs -nic user,model=e1000 (run.ps1 adds it).\n");
        return 1;
    }
    let mut out = Output::new();
    out.str("Card      Intel e1000, hardware address ");
    for (i, b) in info.mac.iter().enumerate() {
        const HEX: &[u8; 16] = b"0123456789abcdef";
        out.bytes(&[HEX[(b >> 4) as usize], HEX[(b & 15) as usize]]);
        if i < 5 {
            out.str(":");
        }
    }
    out.str("\n");
    if !info.configured {
        out.str("Address   none yet: waiting for DHCP to answer\n");
        return 1;
    }
    let mut b = [0u8; 16];
    for (label, ip) in [("Address   ", info.ip), ("Mask      ", info.mask), ("Router    ", info.gateway), ("DNS       ", info.dns)] {
        out.str(label);
        out.str(ip_text(ip, &mut b));
        out.str("\n");
    }
    0
}
