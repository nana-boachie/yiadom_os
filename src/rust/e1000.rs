//! A driver for the Intel 8254x ("e1000") network card: QEMU's default,
//! and common in VirtualBox, VMware and older PCs.
//!
//! The card reads and writes packets straight from RAM through two rings of
//! descriptors: one per received and one per sent packet. Each descriptor
//! points at a 2 KiB buffer. The card owns a receive descriptor until it sets
//! its "done" bit; we hand it back by moving the tail register past it.
use crate::c;

const RX_COUNT: usize = 32;
const TX_COUNT: usize = 8;
const BUFFER: u32 = 2048;

// registers (byte offsets into the card's memory)
const CTRL: u32 = 0x0000;
const EERD: u32 = 0x0014;
const IMC: u32 = 0x00D8;
const RCTL: u32 = 0x0100;
const TCTL: u32 = 0x0400;
const TIPG: u32 = 0x0410;
const RDBAL: u32 = 0x2800;
const RDLEN: u32 = 0x2808;
const RDH: u32 = 0x2810;
const RDT: u32 = 0x2818;
const TDBAL: u32 = 0x3800;
const TDLEN: u32 = 0x3808;
const TDH: u32 = 0x3810;
const TDT: u32 = 0x3818;
const MTA: u32 = 0x5200;
const RAL: u32 = 0x5400;
const RAH: u32 = 0x5404;

/// PCI device ids of e1000 cards that work the same way (vendor 0x8086).
const DEVICES: [u32; 5] = [0x100E, 0x100F, 0x1004, 0x1015, 0x1019];

#[repr(C)]
struct RxDescriptor {
    address: u64,
    length: u16,
    checksum: u16,
    status: u8, // bit 0: the card has filled it
    errors: u8,
    special: u16,
}

#[repr(C)]
struct TxDescriptor {
    address: u64,
    length: u16,
    cso: u8,
    command: u8,
    status: u8, // bit 0: the card has sent it
    css: u8,
    special: u16,
}

pub struct E1000 {
    registers: u32,
    rx: *mut RxDescriptor,
    tx: *mut TxDescriptor,
    rx_next: usize,
    tx_next: usize,
    pub mac: [u8; 6],
}

unsafe fn zeroed_frame() -> u32 {
    let frame = c::pmm_alloc();
    if frame != 0 {
        core::ptr::write_bytes(frame as *mut u8, 0, c::PAGE_SIZE as usize);
    }
    frame
}

impl E1000 {
    fn read(&self, register: u32) -> u32 {
        unsafe { ((self.registers + register) as *const u32).read_volatile() }
    }

    fn write(&self, register: u32, value: u32) {
        unsafe { ((self.registers + register) as *mut u32).write_volatile(value) }
    }

    /// Finds the card on PCI bus 0 and starts it; None if there is none.
    pub unsafe fn start() -> Option<E1000> {
        let device = (0..32).find(|&d| {
            let id = c::pci_read(d, 0);
            id & 0xFFFF == 0x8086 && DEVICES.contains(&(id >> 16))
        })?;
        // let it answer memory accesses and use RAM by itself (bus mastering)
        c::pci_write(device, 4, c::pci_read(device, 4) | 0b110);
        let registers = c::pci_read(device, 0x10) & !0xF;
        for page in 0..32 {
            let at = registers + page * c::PAGE_SIZE;
            if c::paging_map(at, at, 3) == 0 {
                return None;
            }
        }
        // one frame for both rings, then the buffers: two per frame
        let rings = zeroed_frame();
        if rings == 0 {
            return None;
        }
        let mut card = E1000 {
            registers,
            rx: rings as *mut RxDescriptor,
            tx: (rings + 1024) as *mut TxDescriptor,
            rx_next: 0,
            tx_next: 0,
            mac: [0; 6],
        };
        for i in 0..RX_COUNT + TX_COUNT {
            let frame = if i % 2 == 0 { zeroed_frame() } else { 0 };
            if i % 2 == 0 && frame == 0 {
                return None;
            }
            let buffer = if i % 2 == 0 { frame } else { card.buffer_address(i - 1) + BUFFER };
            if i < RX_COUNT {
                (*card.rx.add(i)).address = buffer as u64;
            } else {
                (*card.tx.add(i - RX_COUNT)).address = buffer as u64;
            }
        }

        card.write(CTRL, card.read(CTRL) | 1 << 26); // reset
        for _ in 0..100_000 {
            if card.read(CTRL) & 1 << 26 == 0 {
                break;
            }
        }
        card.write(IMC, 0xFFFF_FFFF); // no interrupts: the network task polls
        // link up, speed found by itself; not resetting the PHY
        card.write(CTRL, (card.read(CTRL) | 1 << 6 | 1 << 5) & !(1 << 3 | 1 << 31 | 1 << 30));
        card.mac = card.read_mac();
        let m = card.mac;
        card.write(RAL, u32::from_le_bytes([m[0], m[1], m[2], m[3]]));
        card.write(RAH, u16::from_le_bytes([m[4], m[5]]) as u32 | 1 << 31);
        for i in 0..128 {
            card.write(MTA + i * 4, 0);
        }

        card.write(RDBAL, rings);
        card.write(RDLEN, (RX_COUNT * 16) as u32);
        card.write(RDH, 0);
        card.write(RDT, (RX_COUNT - 1) as u32);
        // on, accept broadcasts, strip the checksum, 2 KiB buffers
        card.write(RCTL, 1 << 1 | 1 << 15 | 1 << 26);

        card.write(TDBAL, rings + 1024);
        card.write(TDLEN, (TX_COUNT * 16) as u32);
        card.write(TDH, 0);
        card.write(TDT, 0);
        card.write(TCTL, 1 << 1 | 1 << 3 | 15 << 4 | 64 << 12); // on, pad short packets
        card.write(TIPG, 10 | 8 << 10 | 6 << 20);
        Some(card)
    }

    unsafe fn buffer_address(&self, i: usize) -> u32 {
        if i < RX_COUNT {
            (*self.rx.add(i)).address as u32
        } else {
            (*self.tx.add(i - RX_COUNT)).address as u32
        }
    }

    /// The address burnt into the card's EEPROM (QEMU: 52:54:00:12:34:56).
    fn read_mac(&self) -> [u8; 6] {
        let mut mac = [0u8; 6];
        for word in 0..3u32 {
            self.write(EERD, word << 8 | 1);
            let mut value = 0;
            for _ in 0..100_000 {
                value = self.read(EERD);
                if value & 1 << 4 != 0 {
                    break;
                }
            }
            if value & 1 << 4 == 0 {
                // no EEPROM interface: the receive address is already set
                let low = self.read(RAL).to_le_bytes();
                let high = self.read(RAH).to_le_bytes();
                return [low[0], low[1], low[2], low[3], high[0], high[1]];
            }
            mac[word as usize * 2] = (value >> 16) as u8;
            mac[word as usize * 2 + 1] = (value >> 24) as u8;
        }
        mac
    }

    /// The next packet the card has received, if any. Call `received` once
    /// done with it, to give its buffer back.
    pub fn receive(&self) -> Option<&'static [u8]> {
        unsafe {
            let d = &*self.rx.add(self.rx_next);
            if (&raw const d.status).read_volatile() & 1 == 0 {
                return None;
            }
            Some(core::slice::from_raw_parts(d.address as u32 as *const u8, d.length as usize))
        }
    }

    pub fn received(&mut self) {
        unsafe {
            (*self.rx.add(self.rx_next)).status = 0;
        }
        self.write(RDT, self.rx_next as u32);
        self.rx_next = (self.rx_next + 1) % RX_COUNT;
    }

    /// The buffer to build the next packet in (None if the card is still
    /// busy sending every buffer, which in practice never lasts).
    pub fn send_buffer(&mut self) -> Option<&'static mut [u8]> {
        unsafe {
            let d = self.tx.add(self.tx_next);
            for _ in 0..100_000 {
                if (*d).command == 0 || (&raw const (*d).status).read_volatile() & 1 != 0 {
                    return Some(core::slice::from_raw_parts_mut((*d).address as u32 as *mut u8, BUFFER as usize));
                }
            }
            None
        }
    }

    /// Sends the first `length` bytes of the buffer send_buffer gave.
    pub fn send(&mut self, length: usize) {
        unsafe {
            let d = self.tx.add(self.tx_next);
            (*d).length = length as u16;
            (*d).status = 0;
            (*d).command = 1 | 2 | 8; // end of packet, add the checksum, report when sent
        }
        self.tx_next = (self.tx_next + 1) % TX_COUNT;
        self.write(TDT, self.tx_next as u32);
    }
}
