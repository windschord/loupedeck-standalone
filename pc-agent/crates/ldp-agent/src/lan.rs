//! LAN-only peer filter.

use std::net::{IpAddr, Ipv6Addr};

/// True for loopback, RFC 1918 private, link-local and IPv6 unique-local
/// addresses (including IPv4-mapped IPv6 forms of those).
pub fn is_lan(ip: IpAddr) -> bool {
    match ip {
        IpAddr::V4(a) => a.is_loopback() || a.is_private() || a.is_link_local(),
        IpAddr::V6(a) => {
            if let Some(v4) = to_v4(a) {
                return is_lan(IpAddr::V4(v4));
            }
            a.is_loopback() || a.is_unique_local() || a.is_unicast_link_local()
        }
    }
}

fn to_v4(a: Ipv6Addr) -> Option<std::net::Ipv4Addr> {
    a.to_ipv4_mapped()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn ip(s: &str) -> IpAddr {
        s.parse().unwrap()
    }

    #[test]
    fn accepts_lan() {
        for a in [
            "127.0.0.1",
            "10.1.2.3",
            "172.16.0.1",
            "172.31.255.255",
            "192.168.1.10",
            "169.254.1.1",
            "::1",
            "fd12:3456::1",
            "fe80::1",
            "::ffff:192.168.0.5",
        ] {
            assert!(is_lan(ip(a)), "{a}");
        }
    }

    #[test]
    fn rejects_public() {
        for a in [
            "8.8.8.8",
            "172.32.0.1",
            "1.1.1.1",
            "2001:db8::1",
            "2606:4700::1111",
            "::ffff:8.8.8.8",
            "100.64.0.1",
        ] {
            assert!(!is_lan(ip(a)), "{a}");
        }
    }
}
