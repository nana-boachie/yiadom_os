/* net: shows the network card and the address DHCP gave this computer. */
#include "sys.h"

static void show(const char *label, uint32_t ip)
{
    char space[16];
    print(label);
    print(ip_text(ip, space));
    print("\n");
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    struct net_info info;
    net_info(&info);
    if (!info.card) {
        print("No network card found. QEMU needs -nic user,model=e1000 (run.ps1 adds it).\n");
        return 1;
    }
    print("Card      Intel e1000, hardware address ");
    for (int i = 0; i < 6; i++) {
        const char *hex = "0123456789abcdef";
        if (i)
            print(":");
        print_bytes(&hex[info.mac[i] >> 4], 1);
        print_bytes(&hex[info.mac[i] & 15], 1);
    }
    print("\n");
    if (!info.configured) {
        print("Address   none yet: waiting for DHCP to answer\n");
        return 1;
    }
    show("Address   ", info.ip);
    show("Mask      ", info.mask);
    show("Router    ", info.gateway);
    show("DNS       ", info.dns);
    return 0;
}
