-- V010__saas_billing_permissions.sql
-- Seed RBAC permission entries for tenant control-plane and billing routes
-- and grant them to the default admin role.

INSERT INTO sys_menu (parent_id, menu_name, path, component, permission, menu_type, icon, order_num, visible, status)
SELECT 0, 'Create Tenant API Key', '', '', 'saas:apikey:create', 'F', '', 101, 0, 0
WHERE NOT EXISTS (SELECT 1 FROM sys_menu WHERE permission = 'saas:apikey:create');

INSERT INTO sys_menu (parent_id, menu_name, path, component, permission, menu_type, icon, order_num, visible, status)
SELECT 0, 'Revoke Tenant API Key', '', '', 'saas:apikey:delete', 'F', '', 102, 0, 0
WHERE NOT EXISTS (SELECT 1 FROM sys_menu WHERE permission = 'saas:apikey:delete');

INSERT INTO sys_menu (parent_id, menu_name, path, component, permission, menu_type, icon, order_num, visible, status)
SELECT 0, 'Create Tenant Webhook', '', '', 'saas:webhook:create', 'F', '', 103, 0, 0
WHERE NOT EXISTS (SELECT 1 FROM sys_menu WHERE permission = 'saas:webhook:create');

INSERT INTO sys_menu (parent_id, menu_name, path, component, permission, menu_type, icon, order_num, visible, status)
SELECT 0, 'Create Workspace Invite', '', '', 'saas:workspace:invite', 'F', '', 104, 0, 0
WHERE NOT EXISTS (SELECT 1 FROM sys_menu WHERE permission = 'saas:workspace:invite');

INSERT INTO sys_menu (parent_id, menu_name, path, component, permission, menu_type, icon, order_num, visible, status)
SELECT 0, 'Read Tenant Async Job', '', '', 'saas:job:read', 'F', '', 105, 0, 0
WHERE NOT EXISTS (SELECT 1 FROM sys_menu WHERE permission = 'saas:job:read');

INSERT INTO sys_menu (parent_id, menu_name, path, component, permission, menu_type, icon, order_num, visible, status)
SELECT 0, 'Create Billing Checkout', '', '', 'billing:checkout:create', 'F', '', 201, 0, 0
WHERE NOT EXISTS (SELECT 1 FROM sys_menu WHERE permission = 'billing:checkout:create');

INSERT INTO sys_menu (parent_id, menu_name, path, component, permission, menu_type, icon, order_num, visible, status)
SELECT 0, 'Create Billing Refund', '', '', 'billing:refund:create', 'F', '', 202, 0, 0
WHERE NOT EXISTS (SELECT 1 FROM sys_menu WHERE permission = 'billing:refund:create');

INSERT INTO sys_menu (parent_id, menu_name, path, component, permission, menu_type, icon, order_num, visible, status)
SELECT 0, 'Read Billing Invoice', '', '', 'billing:invoice:read', 'F', '', 203, 0, 0
WHERE NOT EXISTS (SELECT 1 FROM sys_menu WHERE permission = 'billing:invoice:read');

INSERT IGNORE INTO sys_role_menu (role_id, menu_id)
SELECT r.role_id, m.menu_id
FROM sys_role r
JOIN sys_menu m
WHERE r.role_key = 'admin'
  AND m.permission IN (
      'saas:apikey:create',
      'saas:apikey:delete',
      'saas:webhook:create',
      'saas:workspace:invite',
      'saas:job:read',
      'billing:checkout:create',
      'billing:refund:create',
      'billing:invoice:read'
  );
