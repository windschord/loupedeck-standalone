//! Atomic, owner-only file writes for secrets and configuration.

use anyhow::{Context, Result};
use std::io::Write;
use std::path::Path;

/// Write `bytes` to `path` atomically and privately.
///
/// The data goes to a randomly named temporary file in the same directory,
/// created exclusively (`O_EXCL`; mode 0600 on Unix), is flushed to disk and
/// then renamed over `path`. A pre-existing temporary file, symlink or
/// differently-permissioned target can therefore neither leak the contents
/// nor redirect the write. On Windows the file inherits the per-user ACL of
/// the profile directory (see the README).
pub fn write_private(path: &Path, bytes: &[u8]) -> Result<()> {
    let dir = match path.parent() {
        Some(d) if !d.as_os_str().is_empty() => d,
        _ => Path::new("."),
    };
    std::fs::create_dir_all(dir).with_context(|| format!("create {}", dir.display()))?;
    let mut f = tempfile::NamedTempFile::new_in(dir)
        .with_context(|| format!("create a temporary file in {}", dir.display()))?;
    f.write_all(bytes)?;
    f.as_file().sync_all()?;
    f.persist(path)
        .map_err(|e| e.error)
        .with_context(|| format!("write {}", path.display()))?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[cfg(unix)]
    fn mode(p: &Path) -> u32 {
        use std::os::unix::fs::PermissionsExt;
        std::fs::metadata(p).unwrap().permissions().mode() & 0o777
    }

    #[test]
    fn writes_and_replaces() {
        let d = tempfile::tempdir().unwrap();
        let p = d.path().join("a").join("secret.json");
        write_private(&p, b"one").unwrap();
        write_private(&p, b"two").unwrap();
        assert_eq!(std::fs::read(&p).unwrap(), b"two");
        // no temporary files are left behind
        assert_eq!(std::fs::read_dir(p.parent().unwrap()).unwrap().count(), 1);
    }

    #[cfg(unix)]
    #[test]
    fn result_is_0600_even_if_target_and_old_tmp_exist() {
        use std::os::unix::fs::PermissionsExt;
        let d = tempfile::tempdir().unwrap();
        let p = d.path().join("ipc.json");
        // existing world-readable target and the old fixed temp name
        std::fs::write(&p, "old").unwrap();
        std::fs::set_permissions(&p, std::fs::Permissions::from_mode(0o644)).unwrap();
        let old_tmp = d.path().join("ipc.json.tmp");
        std::fs::write(&old_tmp, "stale").unwrap();
        std::fs::set_permissions(&old_tmp, std::fs::Permissions::from_mode(0o666)).unwrap();
        write_private(&p, b"secret").unwrap();
        assert_eq!(mode(&p), 0o600);
        assert_eq!(std::fs::read(&p).unwrap(), b"secret");
        // the stale file is neither used nor modified
        assert_eq!(std::fs::read(&old_tmp).unwrap(), b"stale");
    }

    #[cfg(unix)]
    #[test]
    fn symlinks_are_replaced_not_followed() {
        let d = tempfile::tempdir().unwrap();
        let victim = d.path().join("victim");
        std::fs::write(&victim, "keep").unwrap();
        let p = d.path().join("tokens.json");
        std::os::unix::fs::symlink(&victim, &p).unwrap();
        let tmp_link = d.path().join("tokens.json.tmp");
        std::os::unix::fs::symlink(&victim, &tmp_link).unwrap();
        write_private(&p, b"secret").unwrap();
        assert_eq!(std::fs::read(&victim).unwrap(), b"keep");
        assert_eq!(std::fs::read(&p).unwrap(), b"secret");
        assert!(!std::fs::symlink_metadata(&p)
            .unwrap()
            .file_type()
            .is_symlink());
        assert_eq!(mode(&p), 0o600);
    }
}
