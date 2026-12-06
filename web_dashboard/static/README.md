# Smart Wardrobe Dashboard prototype

Run from this directory: `python -m http.server 8000`, then visit http://localhost:8000. No npm dependencies or build step. This is a standalone vanilla HTML/CSS/JS prototype, not an integration with the existing GitHub repository.

## Proposed API contract (not confirmed)
Set `API_URL` in app.js to a read-only HTTPS endpoint with CORS enabled for the dashboard origin. The expected JSON object has four arrays:

```json
{"items":[{"id":"C1","name":"White T-shirt","category":"Shirt","color":"White"}],"events":[{"id":"E1","category":"Shirt","timestamp":"2026-11-30T10:00:00Z"}],"sensors":[{"node_id":"node-01","timestamp":"2026-11-30T10:00:00Z","temperature":28.4,"humidity":58,"light":320,"gas_raw":410,"distance":65}],"alerts":[{"message":"Example alert","timestamp":"2026-11-30T10:00:00Z"}]}
```

Units: Celsius, percent RH, lux, uncalibrated gas raw reading, cm. Confirm actual units and names with firmware/cloud developers. Timestamps ISO 8601 with offset. Each event is assumed already deduplicated upstream. Do not interpret gas_raw as AQI or ppm. Clothing inventory is separate from category-level AI detections. Outfit matching is manual, no AI recommendation. No live data, authentication, Discord delivery, persistence, or actuator control implemented here. No secrets in frontend. Cloud team must implement authenticated write paths and notifications. The read endpoint should expose only authorized non-sensitive data. If source data contains private images or records, require suitable authentication before deployment.

Before integration: agree API shape, garment identification capability, cloud provider, actual sensor units and node IDs. Test real sensor-to-dashboard latency with tester. Commit under each actual contributor's account and declare AI assistance in report.
