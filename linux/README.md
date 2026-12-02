# Мониторинг дисков через VictoriaMetrics на Linux

ESP8266 получает температуру **из VictoriaMetrics**, без отправки с `esp-hdd-bridge`:

```text
выбранные диски → smartctl → disk-control-exporter → Alloy → VictoriaMetrics
                                                                  ↓
                                                            ESP8266 → PWM
```

Обычный `smartctl-exporter` остаётся для графиков отдельных дисков. Отдельный `disk-control-exporter` выполняет новое чтение `smartctl -A -j` при каждом опросе и публикует максимум, только если все выбранные диски доступны. Это необходимо: обычный smartctl-exporter может повторно отдавать закэшированную температуру при ошибке чтения. При ошибке диск-контроль публикует `disk_control_read_success 0`, а температура управления отсутствует.

## Переход с предыдущей версии

Обновите репозиторий. Прежняя прошивка ожидает данные от bridge; новая использует VictoriaMetrics, поэтому нужны **настройка Docker и перепрошивка ESP**. Не удаляйте существующие `config.h`, `stack/.env` и `/etc/esp-hdd-bridge.env`.

После прошивки новой версии остановите старую службу:

```bash
sudo systemctl disable --now esp-hdd-bridge.service
```

Она больше не используется; старые файлы оставлены для прежней прошивки. Пока данные не поступают из VictoriaMetrics, ESP запрашивает 100% PWM.

## 1. Выбор дисков

Нужен реальный Linux-хост с доступом к дискам, Docker Engine с Compose и `smartmontools`:

```bash
sudo apt update
sudo apt install smartmontools curl python3
sudo smartctl --scan-open
lsblk -d -o NAME,MODEL,SERIAL,SIZE,TRAN
ls -l /dev/disk/by-id/
```

Выберите от одного до пяти физических дисков по стабильным путям, **не разделы** `-part1` и т. п. Пример пути ниже нужно заменить:

```bash
sudo smartctl -A -j /dev/disk/by-id/ВАШ_ДИСК
```

В JSON должна существовать `temperature.current` в °C. При ошибке хотя бы одного выбранного диска контроль становится недействительным. Периодическое чтение SMART может разбудить спящий диск.

Создайте `stack/.env`, если его ещё нет; существующий файл не перезаписывайте:

```bash
cp -n stack/.env.example stack/.env
nano stack/.env
```

Задайте в нём реальные стабильные пути через пробел:

```text
HDD_DEVICES="/dev/disk/by-id/ВАШ_ДИСК"
```

Например, для двух дисков: `HDD_DEVICES="/dev/disk/by-id/ДИСК_1 /dev/disk/by-id/ДИСК_2"`. Строки с настройками Grafana в существующем файле сохраните. Для сборки нового экспортера при первом запуске нужен интернет; контейнер работает от root с `privileged: true` и доступом к устройствам хоста.

## 2. Настройка ESP8266

В Arduino IDE установите ESP8266 Core, DHT sensor library, Adafruit Unified Sensor и **ArduinoJson версии 6.21.5**. Подключение и выбор режима PWM описаны в [инструкции ESP](../esp8266_exporter/README.md).

Добавьте в локальный `esp8266_exporter/config.h` IP компьютера с VictoriaMetrics **в той сети, где доступна ESP**, а не IP самой ESP и не `localhost`:

```cpp
#define VM_QUERY_HOST "192.168.1.50"  // заменить на IP Linux-компьютера
#define VM_QUERY_PORT 8429
```

Сохраните существующие настройки Wi-Fi, DHT и PWM. Старый `HDD_CONTROL_TOKEN` можно оставить в файле: новая прошивка его не использует. Загрузите `esp8266_exporter.ino` на плату и откройте Serial Monitor на 115200 baud. Адрес ESP понадобится для запуска Docker.

## 3. Запуск

На Linux узнайте адрес интерфейса для связи с ESP, подставив её IP из Serial Monitor:

```bash
ip -4 route get 192.168.1.123
```

Адрес после `src` — IP Linux; он должен совпадать с `VM_QUERY_HOST` в прошивке. Затем запустите стек из корня проекта, подставив **оба реальных адреса**:

```bash
sudo systemctl start docker
./scripts/start-monitoring.sh --esp-ip 192.168.1.123 --vm-bind 192.168.1.50 --with-hdd --open-browser
```

`--esp-ip` — адрес ESP для Alloy, `--vm-bind` — адрес сетевого интерфейса Linux для запросов ESP. При изменении любого адреса обновите соответствующие настройки; при изменении `VM_QUERY_HOST` нужна перепрошивка. Без `--vm-bind` порт запроса доступен только на localhost, поэтому ESP не подключится.

Порт 8429 обслуживается ограниченным HTTP-прокси: разрешён только чтение `/api/v1/query`. Он не использует аутентификацию и TLS; открывайте его только на доверенном LAN-интерфейсе и при необходимости ограничьте доступ firewall. Основной API VictoriaMetrics на 8428 остаётся на localhost. Не публикуйте порты в интернет.

## 4. Проверка

Замените адреса на свои. Сначала проверьте свежий результат чтения диска в VictoriaMetrics:

```bash
curl -fsSG http://127.0.0.1:8428/api/v1/query --data-urlencode 'query=disk_control_read_success'
curl -fsSG http://127.0.0.1:8428/api/v1/query --data-urlencode 'query=disk_control_max_temperature_celsius'
```

После старта дождитесь опроса Alloy (20 секунд). `disk_control_read_success` должен равняться `1`. Проверьте доступ к прокси с компьютера и, по возможности, с другого устройства в сети ESP:

```bash
curl -fsSG http://192.168.1.50:8429/api/v1/query --data-urlencode 'query=disk_control_max_temperature_celsius'
```

Затем проверьте ESP:

```bash
curl -fsS http://192.168.1.123/metrics | grep -E '^esp8266_(hdd|fan|sensor)'
```

Ожидаются `esp8266_hdd_temperature_data_valid 1`, значение `esp8266_hdd_control_temperature_celsius` и строка `VictoriaMetrics hottest disk` в Serial Monitor. Если также работают DHT, Wi-Fi и TACH и нет перегрева, `esp8266_fan_failsafe_active` станет `0`. После восстановления PWM снижается не быстрее чем на 5 процентных пунктов за 30 секунд.

Grafana: `http://localhost:3000` → **Docker lab → ESP8266 · охлаждение HDD**. VictoriaMetrics: `http://localhost:8428/vmui`. Выберите относительный интервал `Last 5 minutes`.

Portainer доступен на `https://localhost:9443`: при первом входе создайте администратора и выберите локальное Docker-окружение. Контейнеры видны в **Containers**, стек Compose — в **Stacks**; стек, созданный вне Portainer, может иметь ограниченное управление. Данные Portainer хранятся в томе `observability_portainer_data`. Контейнер получает административный доступ к Docker-сокету; не открывайте его веб-интерфейс в интернет.

## 5. Проверка отказа и диагностика

Для демонстрации безопаснее остановить контрольный экспортер, а не физически отключать диск:

```bash
docker compose -f stack/docker-compose.yml -f stack/docker-compose.linux.yml stop disk-control-exporter
```

Не позднее 90 секунд данные должны стать недействительными, а ESP запросить 100% PWM. Это команда и не гарантирует вращение физически. Для восстановления снова запустите **тот же скрипт**, указав ваши IP, и дождитесь появления данных. Не используйте контроллер как единственное средство защиты оборудования до испытаний на вашем стенде.

Если данных нет:

```bash
docker compose -f stack/docker-compose.yml -f stack/docker-compose.linux.yml ps
docker compose -f stack/docker-compose.yml -f stack/docker-compose.linux.yml logs --tail=80 disk-control-exporter alloy victoria-query
```

Проверьте `HDD_DEVICES`, права и `smartctl -A -j`, доступность LAN-порта 8429, IP в ESP и настройки сети. Экспортер читает весь выбранный набор заново; при ошибке одного диска значение максимума не публикуется. При запуске без вентилятора отсутствие TACH ожидаемо вызывает защиту.

Программные тесты:

```bash
sudo apt install g++
g++ -std=c++17 -Wall -Wextra -pedantic tests/cooling_controller_test.cpp -o /tmp/esp-cooling-test
/tmp/esp-cooling-test
python3 -m unittest discover -s tests -p 'test_*.py' -v
```
