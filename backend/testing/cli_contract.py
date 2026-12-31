"""Exercise production CLI wiring without connecting to external services."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def run(*args, success=True, failure_code=1):
    result = subprocess.run(
        [sys.argv[1], *args], capture_output=True, text=True, timeout=15,
        env=dict(os.environ, CNETBOOT_JWT_SECRET="test-secret-" * 5,
                 CNETBOOT_DATABASE_PASSWORD="test-only"))
    if result.returncode != (0 if success else failure_code):
        raise RuntimeError(result.stdout + result.stderr)
    return result.stdout


with tempfile.TemporaryDirectory() as temp:
    for args in [("modules", "--out"), ("modules", "--profile"), ("doctor", "--config"),
                 ("doctor", "--bad-option"), ("doctor", "--profile", "--json"),
                 ("export-artifacts", "--out"), ("serve", "--bad-option")]:
        run(*args, success=False, failure_code=2)
    modules = json.loads(run("modules"))["modules"]
    graph = {m["name"]: m["requires"] for m in modules}
    root = Path(temp)
    profile = sys.argv[3]
    if profile == "kernel":
        assert graph == {"platform": []}
        run("doctor", "--config", sys.argv[2])
        run("export-artifacts", "--out", temp)
        assert not json.loads((root / "openapi.json").read_text(encoding="utf8"))["paths"]
        sys.exit(0)
    assert graph["billing"] == ["platform", "tenant"]
    if profile == "full":
        assert graph["chat"] == ["platform", "ai"]
    else:
        assert "chat" not in graph and "ai" not in graph
    config = root / "application.yaml"
    run("doctor", "--config", str(config), "--json", success=False)
    template = Path(sys.argv[2]).read_text(encoding="utf8").replace(
        '- "*"', '- "https://example.org"')
    if "persistent_volume: false" in template:
        config.write_text(template, encoding="utf8")
        assert "unconfirmed" in run("doctor", "--config", str(config), "--profile",
                                    "prod_durable", "--json", success=False)
        template = template.replace("persistent_volume: false", "persistent_volume: true")
    for service in ("", "mysql", "redis"):
        yaml = template
        if service:
            pos = yaml.index("type: " + service)
            yaml = yaml[:pos] + yaml[pos:].replace("enabled: true", "enabled: false", 1)
        config.write_text(yaml, encoding="utf8")
        result = json.loads(run("doctor", "--config", str(config), "--profile",
                                "prod_durable", "--json", success=not service))
        assert result["ok"] == (not service), result

    previous = os.environ.get("CNETBOOT_PROFILE")
    try:
        os.environ["CNETBOOT_PROFILE"] = "invalid_test_profile"
        run("doctor", "--config", str(config), success=False, failure_code=2)
    finally:
        if previous is None:
            os.environ.pop("CNETBOOT_PROFILE")
        else:
            os.environ["CNETBOOT_PROFILE"] = previous

    run("export-artifacts", "--out", temp)
    paths = json.loads((root / "openapi.json").read_text(encoding="utf8"))["paths"]
    for path, methods in paths.items():
        for operation in methods.values():
            assert operation.get("summary", "").strip(), path
            assert operation.get("operationId", "").strip(), path
            assert operation.get("tags"), path
            params = operation.get("parameters", [])
            for key in re.findall(r"\{([^}]+)\}", path):
                assert sum(p["in"] == "path" and p["name"] == key and p["required"]
                           for p in params) == 1, (path, params)
    assert "get" in paths["/api/system/roles"]
    assert "delete" in paths["/api/system/sessions/{user_id}"]
    assert "get" in paths["/api/system/permissions/tree"]
    proto = (root / "cnetboot.proto").read_text(encoding="utf8")
    login = paths["/api/auth/login"]["post"]
    if "x-grpc-path" in login:
        assert login["x-grpc-path"] == "/cnetboot.v1.AuthService/Login"
        assert "rpc Login(LoginRequest) returns (TokenReply);" in proto
        assert "string username = 1;" in proto and "int64 expires_in = 4;" in proto
        assert "application/x-protobuf" in login["requestBody"]["content"]
        assert "application/x-protobuf" in login["responses"]["200"]["content"]
        if profile == "full":
            assert "rpc CreateChatSession(ChatSessionRequest) returns (ChatSessionResponse);" in proto
            assert "rpc ListLlmProviders(Empty) returns (LlmCatalogResponse);" in proto
        assert "rpc CreateTenantApiKey(CreateApiKeyRequest)" in proto
        webhooks = "/api/v1/saas/webhooks"
        for suffix, verb, method in [
            ("", "post", "CreateTenantWebhook"),
            ("", "get", "WebhookList"),
            ("/{id}", "get", "WebhookRead"),
            ("/{id}", "patch", "WebhookUpdate"),
            ("/{id}", "delete", "WebhookDelete"),
        ]:
            op = paths[webhooks + suffix][verb]
            assert op["x-grpc-path"] == "/cnetboot.v1.SaasService/" + method
            assert proto.count("rpc " + method + "(") == 1
        assert "rpc WebhookCreate(" not in proto
        assert "encrypted_secret" not in proto
        mutation = proto.split("message WebhookUpdateRequest {", 1)[1].split("}", 1)[0]
        assert "optional string id = 4;" in mutation and "tenant_id" not in mutation
        assert "optional int32 enabled = 1;" in mutation
        assert "rpc CreateBillingCheckout(CheckoutRequest)" in proto
        assert "rpc ListSystemUsers(ListSystemUsersRequest)" in proto
        assert "rpc InitMultipartFileUpload(MultipartInitRequest)" in proto
    else:
        assert "service AuthService" not in proto
    for path in ("/api/system/users", "/api/system/roles", "/api/system/users/{id}/authorization"):
        assert set(paths[path]) == {"get"}, path
    refresh = paths["/api/auth/refresh"]["post"]["requestBody"]
    assert not refresh["required"]
    assert refresh["content"]["application/json"]["schema"]["required"] == ["refreshToken"]
    for operation in paths["/api/v1/files"].values():
        assert any(p["in"] == "query" and p["name"] == "key" and p["required"]
                   for p in operation["parameters"])
    if profile == "full":
        chat = paths["/api/v1/chat/sessions/{id}/messages"]["post"]
        assert "content" in chat["requestBody"]["content"]["application/json"]["schema"]["required"]
        assert "text/event-stream" in chat["responses"]["200"]["content"]
    sdk = (root / "client.ts").read_text(encoding="utf8")
    assert "async ingestPaymentWebhook(" not in sdk
    assert "get" in paths["/openapi.json"]
    assert "async webhookList(" in sdk
    for operation, reply in [("uploadTenantFile", "UploadTenantFileResponse"),
                             ("uploadMultipartFilePart", "UploadMultipartFilePartResponse"),
                             ("completeMultipartFileUpload", "CompleteMultipartFileUploadResponse")]:
        assert any("async " + operation + "(" in line and "Promise<" + reply + ">" in line
                   for line in sdk.splitlines()), operation
    if profile == "full":
        assert "content: string" in sdk
    for text in ("refreshToken: string", "accessToken: string",
                 "uploadTenantFile(body: BodyInit", "range?: string): Promise<Response>"):
        assert text in sdk, text
    seed = (root / "rbac_seed.sql").read_text(encoding="utf8")
    for permission in ("role:list", "permission:list", "audit:list", "session:list",
                       "session:revoke", "setting:list"):
        assert "system:" + permission in seed, permission
