export module cnetboot.tenant.dto.file_dto;

import std;
import cnetboot.framework.web.validation;

export namespace cnetboot::tenant::dto {

struct file_upload_response
{
    std::string tenantId;
    std::string key;
    std::string contentType;
    std::uint64_t sizeBytes{};
};

struct file_delete_response
{
    std::string key;
    bool deleted{true};
};

struct multipart_init_request
{
    std::optional<std::string> key;
    std::optional<std::string> contentType;

    void validate(cnetboot::framework::web::validator& v) const
    {
        v.required("key", key.value_or(""))
            .length("key", key.value_or(""), 1, 512);
    }
};

struct multipart_init_response
{
    std::string uploadId;
    std::string tenantId;
    std::string key;
    std::string contentType;
};

struct multipart_part_response
{
    std::string uploadId;
    std::uint32_t partNumber{};
    std::uint64_t sizeBytes{};
    std::string etag;
};

struct multipart_abort_response
{
    std::string uploadId;
    bool aborted{true};
};

} // namespace cnetboot::tenant::dto
