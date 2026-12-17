//! Token storage: OS keyring first, 0600 file as fallback.

use ldp_protocol::mac::{b64_decode, b64_encode};
use std::collections::BTreeMap;
use std::path::PathBuf;
use std::sync::Mutex;

const SERVICE: &str = "ldp-agent";

pub trait TokenStore: Send + Sync {
    fn get(&self, dev: &str) -> Option<Vec<u8>>;
    fn set(&self, dev: &str, token: &[u8]) -> anyhow::Result<()>;
    fn delete(&self, dev: &str);
}

/// In-memory store (tests, ephemeral use).
#[derive(Default)]
pub struct MemoryStore(Mutex<BTreeMap<String, Vec<u8>>>);

impl TokenStore for MemoryStore {
    fn get(&self, dev: &str) -> Option<Vec<u8>> {
        self.0.lock().ok()?.get(dev).cloned()
    }
    fn set(&self, dev: &str, token: &[u8]) -> anyhow::Result<()> {
        self.0
            .lock()
            .map_err(|_| anyhow::anyhow!("poisoned"))?
            .insert(dev.into(), token.to_vec());
        Ok(())
    }
    fn delete(&self, dev: &str) {
        if let Ok(mut m) = self.0.lock() {
            m.remove(dev);
        }
    }
}

/// JSON file `{ "<dev>": "<base64 token>" }`, created with mode 0600 on Unix.
pub struct FileStore {
    path: PathBuf,
    lock: Mutex<()>,
}

impl FileStore {
    pub fn new(path: PathBuf) -> Self {
        Self {
            path,
            lock: Mutex::new(()),
        }
    }

    fn read(&self) -> BTreeMap<String, String> {
        std::fs::read_to_string(&self.path)
            .ok()
            .and_then(|t| serde_json::from_str(&t).ok())
            .unwrap_or_default()
    }

    fn write(&self, m: &BTreeMap<String, String>) -> anyhow::Result<()> {
        use std::io::Write;
        if let Some(dir) = self.path.parent() {
            std::fs::create_dir_all(dir)?;
        }
        let tmp = self.path.with_extension("json.tmp");
        let mut opts = std::fs::OpenOptions::new();
        opts.write(true).create(true).truncate(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            opts.mode(0o600);
        }
        let mut f = opts.open(&tmp)?;
        f.write_all(serde_json::to_string_pretty(m)?.as_bytes())?;
        f.sync_all()?;
        drop(f);
        std::fs::rename(&tmp, &self.path)?;
        Ok(())
    }
}

impl TokenStore for FileStore {
    fn get(&self, dev: &str) -> Option<Vec<u8>> {
        let _g = self.lock.lock().ok()?;
        b64_decode(self.read().get(dev)?)
    }
    fn set(&self, dev: &str, token: &[u8]) -> anyhow::Result<()> {
        let _g = self.lock.lock().map_err(|_| anyhow::anyhow!("poisoned"))?;
        let mut m = self.read();
        m.insert(dev.into(), b64_encode(token));
        self.write(&m)
    }
    fn delete(&self, dev: &str) {
        if let Ok(_g) = self.lock.lock() {
            let mut m = self.read();
            if m.remove(dev).is_some() {
                let _ = self.write(&m);
            }
        }
    }
}

/// OS keyring (Keychain / Credential Manager / Secret Service).
pub struct KeyringStore;

impl KeyringStore {
    fn entry(dev: &str) -> Result<keyring::Entry, keyring::Error> {
        keyring::Entry::new(SERVICE, dev)
    }
}

impl TokenStore for KeyringStore {
    fn get(&self, dev: &str) -> Option<Vec<u8>> {
        Self::entry(dev).ok()?.get_secret().ok()
    }
    fn set(&self, dev: &str, token: &[u8]) -> anyhow::Result<()> {
        Self::entry(dev)?.set_secret(token)?;
        Ok(())
    }
    fn delete(&self, dev: &str) {
        if let Ok(e) = Self::entry(dev) {
            let _ = e.delete_credential();
        }
    }
}

/// Keyring with transparent fallback to the file store.
pub struct LayeredStore {
    primary: Box<dyn TokenStore>,
    fallback: Box<dyn TokenStore>,
}

impl LayeredStore {
    pub fn new(primary: Box<dyn TokenStore>, fallback: Box<dyn TokenStore>) -> Self {
        Self { primary, fallback }
    }

    /// OS keyring, falling back to `<dir>/tokens.json` (0600).
    pub fn system(fallback_file: PathBuf) -> Self {
        Self::new(
            Box::new(KeyringStore),
            Box::new(FileStore::new(fallback_file)),
        )
    }
}

impl TokenStore for LayeredStore {
    fn get(&self, dev: &str) -> Option<Vec<u8>> {
        self.primary.get(dev).or_else(|| self.fallback.get(dev))
    }
    fn set(&self, dev: &str, token: &[u8]) -> anyhow::Result<()> {
        match self.primary.set(dev, token) {
            Ok(()) => {
                // make sure no stale copy remains in the weaker store
                self.fallback.delete(dev);
                Ok(())
            }
            Err(e) => {
                tracing::warn!("keyring unavailable ({e}); storing token in 0600 file");
                self.fallback.set(dev, token)
            }
        }
    }
    fn delete(&self, dev: &str) {
        self.primary.delete(dev);
        self.fallback.delete(dev);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Broken;
    impl TokenStore for Broken {
        fn get(&self, _: &str) -> Option<Vec<u8>> {
            None
        }
        fn set(&self, _: &str, _: &[u8]) -> anyhow::Result<()> {
            anyhow::bail!("no keyring")
        }
        fn delete(&self, _: &str) {}
    }

    #[test]
    fn file_store_roundtrip_and_perms() {
        let d = tempfile::tempdir().unwrap();
        let p = d.path().join("tokens.json");
        let s = FileStore::new(p.clone());
        assert!(s.get("a").is_none());
        s.set("a", &[1; 32]).unwrap();
        s.set("b", &[2; 32]).unwrap();
        assert_eq!(s.get("a").unwrap(), vec![1; 32]);
        s.delete("a");
        assert!(s.get("a").is_none() && s.get("b").is_some());
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mode = std::fs::metadata(&p).unwrap().permissions().mode();
            assert_eq!(mode & 0o777, 0o600);
        }
    }

    #[test]
    fn layered_falls_back_when_keyring_fails() {
        let d = tempfile::tempdir().unwrap();
        let s = LayeredStore::new(
            Box::new(Broken),
            Box::new(FileStore::new(d.path().join("t.json"))),
        );
        s.set("x", &[9; 32]).unwrap();
        assert_eq!(s.get("x").unwrap(), vec![9; 32]);
        s.delete("x");
        assert!(s.get("x").is_none());
    }

    #[test]
    fn layered_prefers_primary_and_clears_fallback() {
        let d = tempfile::tempdir().unwrap();
        let fb = FileStore::new(d.path().join("t.json"));
        fb.set("x", &[1; 32]).unwrap();
        let s = LayeredStore::new(Box::new(MemoryStore::default()), Box::new(fb));
        s.set("x", &[2; 32]).unwrap();
        assert_eq!(s.get("x").unwrap(), vec![2; 32]);
    }
}
