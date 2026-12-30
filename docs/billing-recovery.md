# Billing and outbox recovery

## Upgrade

Drain all old writers and relay workers before applying V013 and V014. Older workers can overwrite new Redis claims and ignore processing leases. Back up MySQL first. V014 leaves historical keys null. It prevents new duplicate billing events but cannot safely merge old rows.

## Checkout

The invoice, checkout session and subscription commit together after a provider call. Preserve attempts without an invoice until the provider confirms the outcome. A running checkout can also appear in this query. Protect session links and QR data as credentials.

```sql
SELECT a.tenant_id, a.invoice_id, a.created_at_ms
FROM billing_checkout_attempt a
LEFT JOIN billing_invoice i ON i.invoice_id = a.invoice_id
WHERE i.invoice_id IS NULL;
```

Match the original invoice and idempotency key against provider records. Do not issue another payment or delete the reservation while the outcome is unknown. Legacy invoices without a saved session return a conflict on replay.

## Refunds

One refund can be pending per invoice. Missing receipts preserve the reservation. Apply a confirmed success or failure through the existing provider notification flow. Compare pending balances and historical discrepancies before any manual correction.

```sql
SELECT i.tenant_id, i.invoice_id, i.captured_minor, i.refunded_minor,
       i.pending_refund_minor, r.refund_id, r.external_refund_id
FROM billing_invoice i
LEFT JOIN billing_refund r ON r.invoice_id = i.invoice_id AND r.status = 'pending'
WHERE i.pending_refund_minor > 0 OR r.refund_id IS NOT NULL;

SELECT i.tenant_id, i.invoice_id, i.captured_minor, i.refunded_minor,
       COALESCE(SUM(r.amount_minor), 0) AS succeeded_total
FROM billing_invoice i
LEFT JOIN billing_refund r ON r.invoice_id = i.invoice_id AND r.status = 'succeeded'
GROUP BY i.tenant_id, i.invoice_id, i.captured_minor, i.refunded_minor
HAVING succeeded_total > i.captured_minor OR succeeded_total <> i.refunded_minor;
```

## Leases and replay

The Redis and memory stores require the owner returned by claim for renewal, completion and abandonment. Unknown commit markers have no automatic expiry. Reconcile the durable business record first.

The relay claims each due row by version. A new owner can take over expired processing rows. An old worker cannot mark the new generation delivered, failed or pending. The scheduler and relay renew leases while their event loop runs. Delivery remains at least once. A receiver must deduplicate X-Webhook-Id before processing side effects. The broker acknowledgment ID is independent of the outbox ID.

Inspect dead letters before replaying. Compare the event with the receiver's durable history, correct the delivery issue, then use replay_dead_letter for a confirmed retry. Historical duplicate rows have different delivery IDs and require business-level checks.

```sql
SELECT id, tenant_id, event_type, aggregate_id, retry_count, status, next_attempt_at
FROM sys_outbox_event
WHERE status IN ('dead_letter','processing','pending')
ORDER BY next_attempt_at LIMIT 100;
```
