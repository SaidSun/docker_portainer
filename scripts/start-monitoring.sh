#!/usr/bin/env bash
set -Eeuo pipefail

ESP_IP="${ESP8266_IP:-10.175.10.230}"
VM_QUERY_BIND_ADDRESS="${VM_QUERY_BIND_ADDRESS:-127.0.0.1}"
SKIP_ESP_CHECK=0
OPEN_BROWSER=0
WITH_HDD=0

usage() {
    cat <<'USAGE'
Usage:
  ./scripts/start-monitoring.sh [options]

Options:
  --esp-ip ADDRESS       ESP8266 IPv4 address (default: 10.175.10.230)
  --vm-bind ADDRESS      Host LAN IPv4 for ESP's read-only VM query endpoint
  --skip-esp-check       Start Docker even when ESP cannot be reached
  --open-browser         Open Grafana after the stack becomes ready
  --with-hdd             Start the Linux smartctl exporter (privileged container)
  -h, --help             Show this help
USAGE
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --esp-ip)
            [[ $# -ge 2 ]] || { echo "Missing value for --esp-ip" >&2; exit 2; }
            ESP_IP="$2"
            shift 2
            ;;
        --skip-esp-check)
            SKIP_ESP_CHECK=1
            shift
            ;;
        --vm-bind)
            [[ $# -ge 2 ]] || { echo "Missing value for --vm-bind" >&2; exit 2; }
            VM_QUERY_BIND_ADDRESS="$2"
            shift 2
            ;;
        --open-browser)
            OPEN_BROWSER=1
            shift
            ;;
        --with-hdd)
            WITH_HDD=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if [[ ! "$ESP_IP" =~ ^[0-9]{1,3}(\.[0-9]{1,3}){3}$ ]]; then
    echo "ESP_IP must be an IPv4 address, for example 10.175.10.230" >&2
    exit 2
fi
if [[ ! "$VM_QUERY_BIND_ADDRESS" =~ ^[0-9]{1,3}(\.[0-9]{1,3}){3}$ ]]; then
    echo "VM query bind address must be an IPv4 address" >&2
    exit 2
fi

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/.." && pwd)"
COMPOSE_DIR="$REPO_ROOT/stack"

if ! command -v docker >/dev/null 2>&1; then
    echo "Docker was not found. Install Docker Engine and Docker Compose first." >&2
    exit 1
fi

echo "Checking Docker Engine..."
if ! docker info >/dev/null 2>&1; then
    echo "Docker Engine is not running. Start Docker and run this script again." >&2
    exit 1
fi

if (( ! SKIP_ESP_CHECK )); then
    echo "Checking ESP8266 at http://$ESP_IP/metrics ..."
    response="$(curl -fsS --connect-timeout 3 --max-time 5 "http://$ESP_IP/metrics")" || {
        echo "ESP8266 is not reachable at $ESP_IP. Check Wi-Fi/IP or use --skip-esp-check." >&2
        exit 1
    }
    if ! grep -q "esp8266_temperature_celsius" <<<"$response"; then
        echo "ESP8266 response does not contain temperature metrics." >&2
        exit 1
    fi
    echo "ESP8266 exporter is reachable."
fi

export ESP8266_IP="$ESP_IP"
export VM_QUERY_BIND_ADDRESS

echo "Checking Docker network observability_net..."
if ! docker network inspect observability_net >/dev/null 2>&1; then
    docker network create observability_net >/dev/null
fi

echo "Starting VictoriaMetrics, Alloy and Grafana..."
(
    cd "$COMPOSE_DIR"
    if (( WITH_HDD )); then
        docker compose -f docker-compose.yml -f docker-compose.linux.yml up -d --build
    else
        docker compose up -d
    fi
)

deadline=$((SECONDS + 90))
health=""
while (( SECONDS < deadline )); do
    health="$(docker inspect -f '{{.State.Health.Status}}' victoria-metrics 2>/dev/null || true)"
    if [[ "$health" == "healthy" ]]; then
        break
    fi
    sleep 2
done

if [[ "$health" != "healthy" ]]; then
    docker compose -f "$COMPOSE_DIR/docker-compose.yml" ps
    echo "VictoriaMetrics did not become healthy within 90 seconds." >&2
    exit 1
fi

echo
echo "Stack is ready."
echo "Grafana:          http://localhost:3000"
echo "Portainer:        https://localhost:9443"
echo "VictoriaMetrics:  http://localhost:8428/vmui"
echo "Alloy:            http://localhost:12345"
echo "ESP VM query:     http://$VM_QUERY_BIND_ADDRESS:8429/api/v1/query"
if (( WITH_HDD )); then
    echo "SMART exporter:   http://localhost:9633/metrics"
    if [[ "$VM_QUERY_BIND_ADDRESS" == "127.0.0.1" ]]; then
        echo "WARNING: VM query is only on localhost; use --vm-bind HOST_LAN_IP for ESP." >&2
    fi
    echo "Selected disks: configure HDD_DEVICES in stack/.env (see linux/README.md)."
else
    echo "Linux HDD monitoring: see linux/README.md to configure and start the SMART services."
fi
echo

if (( OPEN_BROWSER )) && command -v xdg-open >/dev/null 2>&1; then
    xdg-open "http://localhost:3000" >/dev/null 2>&1 &
fi

printf '%s\n' "http://localhost:3000"
