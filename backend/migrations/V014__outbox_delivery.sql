-- DDL can commit before the migration history row. Resume safely on restart.
-- Existing rows retain NULL event keys. A relay increments the version on takeover.
SET @boot_ddl = IF(EXISTS(SELECT 1 FROM information_schema.columns
    WHERE table_schema=DATABASE() AND table_name='sys_outbox_event' AND column_name='lease_version'),
    'DO 0', 'ALTER TABLE sys_outbox_event ADD COLUMN lease_version BIGINT NOT NULL DEFAULT 0');
PREPARE boot_stmt FROM @boot_ddl;
EXECUTE boot_stmt;
DEALLOCATE PREPARE boot_stmt;

SET @boot_ddl = IF(EXISTS(SELECT 1 FROM information_schema.columns
    WHERE table_schema=DATABASE() AND table_name='sys_outbox_event' AND column_name='event_key'),
    'DO 0', 'ALTER TABLE sys_outbox_event ADD COLUMN event_key VARBINARY(512) NULL');
PREPARE boot_stmt FROM @boot_ddl;
EXECUTE boot_stmt;
DEALLOCATE PREPARE boot_stmt;

SET @boot_ddl = IF(EXISTS(SELECT 1 FROM information_schema.statistics
    WHERE table_schema=DATABASE() AND table_name='sys_outbox_event' AND index_name='uq_outbox_tenant_event'),
    'DO 0', 'ALTER TABLE sys_outbox_event ADD UNIQUE KEY uq_outbox_tenant_event (tenant_id, event_key)');
PREPARE boot_stmt FROM @boot_ddl;
EXECUTE boot_stmt;
DEALLOCATE PREPARE boot_stmt;
