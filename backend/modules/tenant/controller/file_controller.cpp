module cnetboot.tenant.controller.file_controller;

import std;
import cnetmod.protocol.http;
import cnetboot.tenant.service.file_service;
import cnetboot.framework.web.api_router;
import cnetboot.framework.web.resource_engine;
import cnetboot.framework.web.file_transfer;
import cnetboot.framework.web.openapi;
import cnetboot.tenant.dto.file_dto;

namespace cnetboot::tenant {
namespace {

namespace web = cnetboot::framework::web;

} // namespace

void declare_file_routes(cnetmod::http::router& routes, file_routes_context context)
{
    if (!web::route_enabled(context.mode, context.capsules, context.files))
        return;

    auto files = std::move(context.files);
    const web::file_transfer transfer{files, context.capsules};
    web::api_router api{routes, context.openapi, context.capsules};

    api.stream_put<dto::file_upload_response>({
            .path = "/api/v1/files",
            .summary = "Upload a tenant-scoped file to local or S3 object storage (?key=<path>)",
            .operation_id = "uploadTenantFile",
            .tag = "files",
            .permission = "saas:file:write",
            .max_body_bytes = file_service::max_upload_bytes,
            .success_status = 201,
            .parameters = {{.name = "key", .required = true}},
            .binary_request = true,
        },
        transfer.upload<dto::file_upload_response>());

    api.raw_get({
            .path = "/api/v1/files",
            .summary = "Stream or Range-download a tenant-scoped file (?key=<path>, supports HTTP Range)",
            .operation_id = "downloadTenantFile",
            .tag = "files",
            .permission = "saas:file:read",
            .parameters = {{.name = "key", .required = true},
                           {.name = "Range", .in = "header"}},
            .binary_response = true,
        },
        transfer.download());

    auto operations = web::service_api<file_service>::bind(api, context.mode, files);
    operations.del<&file_service::remove>({
            .path = "/api/v1/files",
            .summary = "Delete a tenant-scoped file from local or S3 object storage (?key=<path>)",
            .operation_id = "deleteTenantFile",
            .tag = "files",
            .permission = "saas:file:delete",
            .parameters = {{.name = "key", .required = true}},
        });

    api.raw_head({
            .path = "/api/v1/files",
            .summary = "Inspect tenant-scoped file metadata and Accept-Ranges capability (?key=<path>)",
            .operation_id = "headTenantFile",
            .tag = "files",
            .permission = "saas:file:read",
            .parameters = {{.name = "key", .required = true}},
        },
        transfer.download(true));

    operations.post<&file_service::begin>({
            .path = "/api/v1/files/multipart/init",
            .summary = "Initiate a resumable multipart file upload",
            .operation_id = "initMultipartFileUpload",
            .tag = "files",
            .permission = "saas:file:write",
            .success_status = 201,
        });

    api.stream_put<dto::multipart_part_response>({
            .path = "/api/v1/files/multipart/:uploadId/parts/:partNumber",
            .summary = "Upload or overwrite one numbered part of a multipart upload",
            .operation_id = "uploadMultipartFilePart",
            .tag = "files",
            .permission = "saas:file:write",
            .max_body_bytes = file_service::max_upload_bytes,
            .binary_request = true,
        },
        transfer.part<dto::multipart_part_response>());

    api.raw_post<void, dto::file_upload_response>({
            .path = "/api/v1/files/multipart/:uploadId/complete",
            .summary = "Stream-merge all uploaded parts into the final tenant file",
            .operation_id = "completeMultipartFileUpload",
            .tag = "files",
            .permission = "saas:file:write",
            .success_status = 201,
        },
        transfer.complete<dto::file_upload_response>());

    operations.del<&file_service::abort>({
            .path = "/api/v1/files/multipart/:uploadId",
            .summary = "Abort a multipart upload and purge temporary part files",
            .operation_id = "abortMultipartFileUpload",
            .tag = "files",
            .permission = "saas:file:write",
        });
}

} // namespace cnetboot::tenant
