use std::collections::HashMap;

use serde::{Deserialize, Serialize};

use crate::engine::error::LabError;

#[derive(Debug, Clone, Deserialize)]
struct IpConfig {
    port: u16,
}

#[derive(Debug, Clone, Deserialize)]
struct ScopeSpec {
    #[allow(dead_code)]
    description: String,
    #[allow(dead_code)]
    default_ip: String,
    idn_pattern: String,
    #[allow(dead_code)]
    endian: String,
    #[allow(dead_code)]
    quirks: String,
    cmds: HashMap<String, String>,
}

#[derive(Debug, Clone, Deserialize)]
struct ScopeLibrary {
    ip_config: Option<IpConfig>,
    #[serde(rename = "OSCILLOSCOPES")]
    scopes: HashMap<String, ScopeSpec>,
}

#[derive(Debug, Clone, Serialize)]
pub struct BrandInfo {
    pub brand: String,
    pub description: String,
    pub default_ip: String,
    pub idn_pattern: String,
    pub endian: String,
    pub quirks: String,
    pub commands: Vec<(String, String)>,
}

#[derive(Debug, Clone)]
pub struct DialectTable {
    default_port: u16,
    scopes: HashMap<String, ScopeSpec>,
}

impl DialectTable {
    pub fn load() -> Result<Self, LabError> {
        let yaml = include_str!("oscilloscope.yaml");
        let lib: ScopeLibrary =
            serde_yaml::from_str(yaml).map_err(|e| LabError::Yaml(e.to_string()))?;
        Ok(Self {
            default_port: lib.ip_config.map(|c| c.port).unwrap_or(5025),
            scopes: lib.scopes,
        })
    }

    pub fn default_port(&self) -> u16 {
        self.default_port
    }

    pub fn brands(&self) -> Vec<String> {
        let mut b: Vec<String> = self.scopes.keys().cloned().collect();
        b.sort();
        b
    }

    pub fn brand_info(&self, brand: &str) -> Result<BrandInfo, LabError> {
        let spec = self.scopes.get(brand).ok_or_else(|| {
            LabError::Config(format!(
                "unknown brand '{brand}', available: {}",
                self.brands().join(", ")
            ))
        })?;
        let mut commands: Vec<(String, String)> = spec
            .cmds
            .iter()
            .map(|(k, v)| (k.clone(), v.clone()))
            .collect();
        commands.sort_by(|a, b| a.0.cmp(&b.0));
        Ok(BrandInfo {
            brand: brand.to_string(),
            description: spec.description.clone(),
            default_ip: spec.default_ip.clone(),
            idn_pattern: spec.idn_pattern.clone(),
            endian: spec.endian.clone(),
            quirks: spec.quirks.clone(),
            commands,
        })
    }

    pub fn detect(&self, idn: &str) -> Result<String, LabError> {
        let upper = idn.to_uppercase();
        self.scopes
            .iter()
            .find(|(_, spec)| upper.contains(&spec.idn_pattern.to_uppercase()))
            .map(|(brand, _)| brand.clone())
            .ok_or_else(|| LabError::Config(format!("no brand matches *IDN? reply: {idn}")))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn loads_brands() {
        let table = DialectTable::load().unwrap();
        assert!(!table.brands().is_empty());
    }

    #[test]
    fn detects_idn() {
        let table = DialectTable::load().unwrap();
        let brand = table
            .detect("RIGOL TECHNOLOGIES,DS1102E,CN1234,00.01.00")
            .unwrap();
        assert_eq!(brand, "RIGOL");
    }
}
