-- Only generated permissions claim this key. Preserve existing menu IDs,
-- role assignments and manual entries, including duplicate or empty labels.
ALTER TABLE sys_menu
    ADD COLUMN route_permission VARCHAR(128) NULL,
    ADD UNIQUE KEY uq_sys_menu_route_permission (route_permission);
