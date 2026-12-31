//! mDNS announcement (`_ldpagent._tcp`, TXT: ver, id, name).

use crate::config::Config;
use ldp_protocol::{PROTOCOL_VERSION, SERVICE_TYPE};
use mdns_sd::{ServiceDaemon, ServiceInfo};

pub fn service_info(cfg: &Config, port: u16) -> anyhow::Result<ServiceInfo> {
    let name = cfg.display_name();
    let ver = PROTOCOL_VERSION.to_string();
    let props = [
        ("ver", ver.as_str()),
        ("id", cfg.id.as_str()),
        ("name", name.as_str()),
    ];
    let host = format!("ldp-{}.local.", cfg.id);
    Ok(ServiceInfo::new(SERVICE_TYPE, &name, &host, "", port, &props[..])?.enable_addr_auto())
}

/// Keeps the announcement alive; unregisters on drop.
pub struct Announcer {
    daemon: ServiceDaemon,
}

impl Announcer {
    pub fn start(cfg: &Config, port: u16) -> anyhow::Result<Self> {
        let daemon = ServiceDaemon::new()?;
        daemon.register(service_info(cfg, port)?)?;
        Ok(Self { daemon })
    }
}

impl Drop for Announcer {
    fn drop(&mut self) {
        let _ = self.daemon.shutdown();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn txt_properties() {
        let cfg = Config {
            id: "0123456789abcdef".into(),
            name: "desk".into(),
            ..Config::default()
        };
        let info = service_info(&cfg, 47800).unwrap();
        assert_eq!(info.get_type(), SERVICE_TYPE);
        assert_eq!(info.get_port(), 47800);
        let p = info.get_properties();
        assert_eq!(p.get_property_val_str("ver"), Some("1"));
        assert_eq!(p.get_property_val_str("id"), Some("0123456789abcdef"));
        assert_eq!(p.get_property_val_str("name"), Some("desk"));
    }
}
