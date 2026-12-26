# cnetBoot

[English](README.md) | 简体中文

[![CI](https://github.com/banderzhm/cnetBoot/actions/workflows/build.yml/badge.svg)](https://github.com/banderzhm/cnetBoot/actions/workflows/build.yml)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C.svg)](https://isocpp.org/)
[![License: MITNC-1.0](https://img.shields.io/badge/License-MITNC--1.0-red.svg)](https://github.com/the-shop/mitnc/blob/main/LICENSE)

**一个开箱即用、单二进制交付的 C++23 多租户 SaaS 后端基座（基于 [`cnetmod`](https://github.com/banderzhm/cnetmod) 构建）。**

---

## 项目定位

做一个真正能商用的后端系统，通常要先把账号、权限、多租户、计费、文件上传、消息队列、监控告警这些底座折腾几个月，才能开始写第一行业务代码。

**cnetBoot 的定位，就是把这套通用商业底座一次做好，让你从第一天直接写业务：**
- **不绑死任何垂直行业**：不含具体业务代码，纯净通用，拿来就能扩展你自己的业务模块。
- **原生性能 + 清晰工程结构**：拥有 C++23 的高吞吐与极低内存占用，同时保持类似 Spring Boot 的清晰分层体验。
- **开箱即生产**：自带启动自检、监控大盘、压测脚本与自动化发布流水线，不是玩具脚手架。

---

## 开箱能干什么

### 1. 账号、组织与权限体系
- 开箱即用的用户、角色、菜单权限与多级部门管理。
- 原生支持多租户隔离与上下级组织数据权限。
- 完整的登录、令牌刷新、强制下线、防爆破锁定，以及企业单点登录（OIDC / SSO）。

### 2. 多租户运营与商业变现
- 租户全生命周期能力：租户管理、API Key、Webhook 订阅、合规数据导出与租户挂起。
- 内置套餐、订阅、账单、退款与记账能力。
- 内置 **Stripe、支付宝、微信支付** 对接骨架，按需配置密钥即可启用。

### 3. 本机文件与大文件传输
- **不依赖云 OSS 也能直接用本机磁盘存储**，需要时可一键切换到 **S3 / MinIO / Cloudflare R2**。
- 原生支持**大文件分片上传、断点续传下载**，以及异常中断分片的自动定时清理。

### 4. 按需启用的 AI 与对话能力
- 支持多厂商、多模型、多密钥接入，并自带用量计量。
- 内置通用多轮流式对话接口，可直接对接前端产品。
- 默认保持关闭状态，不需要 AI 时零负担。

### 5. 异步任务与高可用保障
- 内置分布式定时任务与可插拔消息队列（按需切换本地表、Redis、RabbitMQ、Kafka、MQTT）。
- 面对数据库或消息队列偶发抖动可自动恢复，停机时平滑排空在途请求，不丢业务。

### 6. 研发与运维提效
- **单二进制多功能**：启动服务、上线前配置自检（`doctor`）、离线一键导出 OpenAPI 文档、前端 TypeScript SDK 与权限初始化 SQL（`export-artifacts`）。
- **开箱即用的监控与压测**：一条命令拉起 Prometheus + 预置 Grafana 监控大盘，配合内置 `k6` 脚本随时做高压稳定性测试。

---

## 适合谁用

- 希望用 **C++ 的高性能与低服务器成本** 打造 SaaS 平台、企业后台或 AI 应用，又不想从零重复搭建认证、权限、计费、文件与监控体系的个人开发者与团队。

---

## 快速开始

### 1. 拉取仓库

```bash
git clone --recurse-submodules --shallow-submodules https://github.com/banderzhm/cnetBoot.git
cd cnetBoot
```

### 2. 编译构建

**Linux / WSL2（Clang 23）**
```bash
./script/wsl_clang_3rdparty_build.sh
CNETBOOT_BUILD_TESTING=ON ./script/wsl_clang_build.sh
```

**Windows（MSVC）**
```powershell
.\script\windows_3rdparty_build.ps1
.\script\windows_build.ps1 -BuildTests
```

### 3. 启动运行

```bash
# 配置基础环境变量
export CNETBOOT_DATABASE_PASSWORD='cnetboot_dev_password'
export CNETBOOT_JWT_SECRET='replace-with-at-least-32-characters'
export CNETBOOT_VAULT_KEY='replace-with-at-least-32-characters'

# 一键启动 MySQL + Redis + cnetBoot（加上 --profile monitoring 可在 3000 端口直接打开 Grafana 大盘）
docker compose up -d

# 或直接运行本地单二进制
./backend/build-clang/cnetboot_server doctor --config backend/build-clang/application.yaml
./backend/build-clang/cnetboot_server serve --config backend/build-clang/application.yaml
```

---

## 扩展你自己的业务

直接在 `backend/modules/<你的业务>/` 下新增业务模块即可，无需改动核心框架。
完整开发规范与模块扩展指南请查阅 [`AGENTS.md`](AGENTS.md)（同时适用于人类开发者与 AI 编程助手）。
