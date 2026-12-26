import http from "k6/http";
import { check, sleep } from "k6";

// cnetBoot k6 stress & soak verification script.
// Examples:
//   docker run --rm --network host -i grafana/k6 run - < script/soak_test.js
//   docker run --rm --network host -e MODE=soak -e VUS=80 -e DURATION=30m -i grafana/k6 run - < script/soak_test.js

const BASE_URL = __ENV.BASE_URL || "http://127.0.0.1:8080";
const MODE = (__ENV.MODE || "smoke").toLowerCase();
const VUS = Number(__ENV.VUS || 30);
const DURATION = __ENV.DURATION || "30s";

function buildScenarios() {
  if (MODE === "soak") {
    return {
      soak: {
        executor: "constant-vus",
        vus: VUS,
        duration: DURATION,
      },
    };
  }
  if (MODE === "stress") {
    return {
      stress: {
        executor: "ramping-vus",
        startVUs: 10,
        stages: [
          { duration: "15s", target: 50 },
          { duration: "30s", target: 150 },
          { duration: "30s", target: 300 },
          { duration: "15s", target: 0 },
        ],
      },
    };
  }
  return {
    smoke: {
      executor: "constant-vus",
      vus: VUS,
      duration: DURATION,
    },
  };
}

export const options = {
  scenarios: buildScenarios(),
  thresholds: {
    http_req_failed: ["rate<0.01"],
    http_req_duration: ["p(95)<100", "p(99)<250"],
  },
};

export default function () {
  const live = http.get(`${BASE_URL}/health/live`);
  check(live, {
    "live 200": (r) => r.status === 200,
    "live UP": (r) => r.body && r.body.includes('"status":"UP"'),
  });

  const ready = http.get(`${BASE_URL}/health/ready`);
  check(ready, {
    "ready 200": (r) => r.status === 200,
    "ready UP": (r) => r.body && r.body.includes('"status":"UP"'),
  });

  const docs = http.get(`${BASE_URL}/openapi/client.ts`);
  check(docs, {
    "sdk 200": (r) => r.status === 200,
  });

  if (__ITER % 20 === 0) {
    const metrics = http.get(`${BASE_URL}/metrics`);
    check(metrics, {
      "metrics 200": (r) => r.status === 200,
      "has rss metric": (r) =>
        r.body && r.body.includes("cnetboot_process_resident_memory_bytes"),
    });
  }

  sleep(0.02);
}
