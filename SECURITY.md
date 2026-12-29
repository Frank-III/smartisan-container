# 安全政策 / Security Policy

## 报告安全漏洞 / Reporting a vulnerability

请**不要**在公开 Issue 或 Discussions 中披露安全漏洞。请使用 GitHub 的 [Report a vulnerability](https://github.com/Frank-III/smartisan-container/security/advisories/new) 私下提交报告，只有项目维护者可见。

Please **do not** open a public issue or discussion for security problems. Use GitHub's [Report a vulnerability](https://github.com/Frank-III/smartisan-container/security/advisories/new) form so only maintainers can see it.

提交时请尽量包含：
- 受影响的 APK 版本（`versionCode` / `versionName`）
- 复现步骤或最小 PoC
- 潜在安全影响评估

在修复发布前，请协助保密（最长 90 天）。

---

## 安全边界说明 / Scope & threat model

### 属于安全漏洞的情况 / In scope
- 容器内的应用或输入包能够突破容器边界，越权访问本应用未被宿主 Android 授予的宿主数据或功能，或篡改宿主应用自身核心二进制。
- 宿主上的其他普通 Android 应用能够未经授权读取或修改容器私有数据与配置。
- 构建或发布供应链（Release 产物、校验流程）存在被篡改风险。

### 不属于安全漏洞的情况 / Out of scope
- **容器内的虚拟 root（UID 0）权限**：容器内进程以虚拟 UID 0 运行是设计使然，其在宿主 Android 内核层面仅具备一个普通非特权 Android 应用的沙盒权限。
- **客户系统或第三方应用自身的漏洞**：请向对应上游项目或厂商报告。

### 使用前须知 / What to know before using
- **单应用沙盒共享**：容器内的所有进程共享宿主 Android 分配给 `com.smartisan.container` 的同一个应用沙盒权限，容器内部的 Android 权限与 SELinux 仅作兼容模拟，**无法提供强安全隔离**。请勿在容器内安装不信任的应用，也不要在容器内登录高敏感账户。
- **软件 KeyMint**：容器内密钥服务为纯软件实现，密钥存储在应用私有目录中，仅受宿主 Android 应用沙盒保护，而非硬件级安全芯片（TEE/StrongBox）。

---

## 验证发布包完整性 / Verifying release APKs

每次正式 Release 都会在发布说明中附带 APK 的 `SHA-256` 校验值与签名证书指纹。安装前建议核对：

```bash
# 1. 校验文件 SHA-256
sha256sum SmartisanContainer-*.apk

# 2. 校验 APK 签名证书指纹
apksigner verify --print-certs SmartisanContainer-*.apk
```

<!-- 首个正式 Release 签名密钥确定后，在此处补充官方发布证书 SHA-256 指纹 -->
官方发布签名证书 SHA-256 指纹将在首个公开发布版本固定后补充于此。
