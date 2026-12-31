/**
 * @brief Tenant-scoped file storage HTTP routes (single upload, multipart form,
 *        resumable multipart upload, HEAD probe, and RFC 9110 Range streaming download).
 */
export module cnetboot.tenant.controller.file_controller;

import std;
import cnetboot.framework.web.resource_engine;
import cnetboot.tenant.service.file_service;

export namespace cnetboot::tenant {

void bind_file(cnetboot::framework::web::service_api<file_service> api);

} // namespace cnetboot::tenant
