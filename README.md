# Мониторинг игрового C++-сервера

Репозиторий содержит исходный код игрового сервера на C++ и Python-утилиту
мониторинга. Docker-образ собирает C++-сервер через Conan и CMake, устанавливает
Python-зависимости и запускает `monitoring_server.sh`. Скрипт запускает сервер,
сборщик логов и FastAPI-панель в одном контейнере.

## Требования

- Docker Engine или Docker Desktop с поддержкой сборки образов.
- Запущенный PostgreSQL, доступный из контейнера. Приложение создаёт таблицы в
  уже существующей базе, но не устанавливает и не создаёт сам сервер PostgreSQL
  или базу данных.
- Для сборки вне Docker на WSL/Linux: Python 3, pip, CMake и C++ toolchain.

## Настройка подключения к PostgreSQL

Создайте локальный файл URL для контейнера:

```bash
cp database_url.container.txt.example database_url.container.txt
```

Укажите пароль существующего пользователя PostgreSQL вместо
`URL_ENCODED_PASSWORD`. В URL для контейнера используйте
`host.docker.internal`, а не `127.0.0.1`: внутри контейнера `127.0.0.1`
указывает на сам контейнер. Если пароль содержит `@`, `/`, `:`, `#` или другие
зарезервированные символы URL, закодируйте их в percent-encoding.

Файл `database_url.container.txt` добавлен в `.gitignore` и будет подключён в
контейнер только для чтения. Не коммитьте его и не помещайте пароль в Dockerfile.
База данных `server_observatory` должна быть заранее создана. Пользователю
PostgreSQL нужны права на создание таблиц и индексов в схеме `public`.

Для подключения к PostgreSQL на хосте Docker ниже добавляется сопоставление
`host.docker.internal` с адресом хоста. PostgreSQL должен принимать соединения
с Docker-сети: настройте `listen_addresses`, правило `pg_hba.conf` только для
нужной Docker-подсети и firewall. Не открывайте PostgreSQL всему интернету.
Для Docker Desktop на WSL2 используйте адрес `host.docker.internal`, который
предоставляет Docker Desktop.

### Настройка PostgreSQL на WSL/Linux для подключения из Docker

Если контейнер сообщает `Connection refused`, проверьте, что PostgreSQL
запущен и слушает интерфейс Docker-шлюза, а не только `127.0.0.1`. Следующие
команды приведены для Docker Engine в WSL/Linux и порта PostgreSQL `5433`.
Выполняйте команды на хосте, не внутри контейнера. Сначала узнайте адрес
шлюза и подсеть Docker:

```bash
docker network inspect bridge \
  --format 'Docker gateway={{(index .IPAM.Config 0).Gateway}} subnet={{(index .IPAM.Config 0).Subnet}}'
```

Например, результат может быть `gateway=172.17.0.1 subnet=172.17.0.0/16`.
Подставляйте в дальнейшие команды значения, полученные на своей машине.
Узнайте текущие настройки и расположение конфигурационных файлов PostgreSQL:

```bash
sudo -u postgres psql -p 5433 -d postgres -c \
  "SHOW config_file; SHOW hba_file; SHOW listen_addresses; SHOW port;"
```

Добавьте адрес Docker-шлюза к адресам прослушивания. Например, для шлюза
`172.17.0.1`:

```bash
sudo -u postgres psql -p 5433 -d postgres -c \
  "ALTER SYSTEM SET listen_addresses = 'localhost,172.17.0.1';"
```

Откройте файл `pg_hba.conf`, путь к которому показала команда `SHOW hba_file`
(типичный путь в Ubuntu — `/etc/postgresql/<версия>/main/pg_hba.conf`):

```bash
sudo nano /etc/postgresql/<версия>/main/pg_hba.conf
```

Добавьте правило для нужной базы, пользователя и Docker-подсети. Например,
для базы `server_observatory`, пользователя `postgres` и подсети
`172.17.0.0/16`:

```text
host    server_observatory    postgres    172.17.0.0/16    scram-sha-256
```

Разместите правило выше более общих правил, которые могут совпасть с этим
подключением. Если существующие правила хоста используют `md5`, укажите здесь
`md5`; метод должен соответствовать настройке пароля пользователя. Сохраните
файл и выйдите из редактора. Правило разрешает только указанную подсеть; не
заменяйте адрес подсети на `0.0.0.0/0`.

Изменение `listen_addresses` требует перезапуска PostgreSQL. В Ubuntu/WSL с
работающим systemd выполните:

```bash
sudo systemctl restart postgresql
```

Если systemd недоступен, найдите версию и имя кластера, затем перезапустите
его напрямую:

```bash
pg_lsclusters
sudo pg_ctlcluster <версия> <имя-кластера> restart
```

Например, для кластера версии `16` с именем `main` команда будет
`sudo pg_ctlcluster 16 main restart`. Убедитесь, что PostgreSQL слушает
локальный адрес и адрес шлюза на порту `5433`:

```bash
sudo ss -ltnp | grep ':5433'
```

После этого URL контейнера должен указывать на `host.docker.internal:5433`, а
запуск контейнера — включать параметр
`--add-host=host.docker.internal:host-gateway`, как в примере ниже.

### Просмотр содержимого таблиц

Подключитесь к базе с хоста (команда запросит пароль пользователя PostgreSQL):

```bash
psql -h 127.0.0.1 -p 5433 -U postgres -d server_observatory
```

В интерактивной оболочке `psql` выполните запросы, чтобы увидеть до 50 самых
новых записей логов и снимков метрик:

```sql
SELECT * FROM public.server_logs ORDER BY observed_at DESC LIMIT 50;
SELECT * FROM public.server_snapshots ORDER BY captured_at DESC LIMIT 50;
```

Чтобы посмотреть структуру столбцов, типы данных, индексы и другие свойства
таблиц, используйте команды `psql`:

```text
\d+ public.server_logs
\d+ public.server_snapshots
```

Команда `\q` завершает сеанс `psql`.

## Сборка и запуск контейнера

Выполняйте команды из корня репозитория, где находится этот `Dockerfile`:

```bash
docker build -t cpp-server-monitor:latest .
docker run --name cpp-server-monitor \
  --add-host=host.docker.internal:host-gateway \
  --publish 8000:8000 \
  --publish 8080:8080 \
  --mount "type=bind,src=$(pwd)/database_url.container.txt,dst=/run/secrets/database_url.txt,readonly" \
  --mount source=game-server-state,target=/var/lib/game_server \
  cpp-server-monitor:latest
```

Откройте `http://localhost:8000` для панели мониторинга и
`http://localhost:8080` для игрового сервера. Для остановки нажмите `Ctrl+C`;
перезапуск именованного контейнера выполняется командой
`docker start -a cpp-server-monitor`. Игровое состояние сохраняется в Docker
volume `game-server-state`. Чтобы удалить контейнер, остановите его и выполните
`docker rm cpp-server-monitor`; volume можно оставить, чтобы сохранить состояние.

В образ включаются необходимые C++-файлы из `cpp/` (CMakeLists, conanfile,
исходники, конфигурация и игровые статические файлы). На этапе `build`
устанавливается Conan, загружается Boost и компилируется сервер. В финальном
образе остаются собранный сервер, Python-приложение и системные утилиты,
которые нужны сборщику ресурсов. Точка входа читает URL-файл с правами root,
передаёт его приложению и немедленно понижает привилегии до непривилегированного
пользователя `monitor`; сам монитор и сервер работают не от root. Это позволяет
монтировать локальный URL-файл с правами `0600`.

Во время старта приложение подключается к PostgreSQL и создаёт отсутствующие
таблицы `server_logs`, `server_snapshots` и необходимые индексы. В логах
контейнера появится строка `PostgreSQL ready` с выбранной базой и таблицами.
Проверить подключение и число строк можно так:

```bash
curl http://localhost:8000/api/health
docker logs cpp-server-monitor
```

`server_logs` получает отдельную запись на каждое сообщение лога; снимок
метрик записывается примерно раз в минуту. По умолчанию старые логи удаляются
через 7 дней, снимки — через 30 дней.

Если контейнер завершается при старте, сначала проверьте доступность PostgreSQL,
адрес и пароль в URL, существование базы и права пользователя. В URL должен быть
порт хоста PostgreSQL (`5433` в примере); порт внутри контейнера не подменяется.
На Linux, если `host-gateway` не поддерживается используемой версией Docker,
обновите Docker Engine или настройте адрес шлюза Docker-сети явно.

## Примеры запросов к игровому API

Все примеры ниже выполняются на машине, где запущен контейнер. После успешного
запроса входа сервер возвращает токен игрока. Скопируйте его в переменную
`PLAYER_TOKEN` в текущем терминале; используйте именно токен, полученный в вашем
запуске сервера. Не сохраняйте реальные токены в README или Git.

Создать игрока и получить токен:

```bash
curl -i -X POST http://localhost:8080/api/v1/game/join \
  -H "Content-Type: application/json" \
  -d '{"userName": "Daniel", "mapId": "map1"}'

read -r -s -p "Токен игрока из ответа сервера: " PLAYER_TOKEN
printf '\n'
```

Получить список игроков:

```bash
curl -i http://localhost:8080/api/v1/game/players \
  --oauth2-bearer "$PLAYER_TOKEN"
```

Получить состояние игрока:

```bash
curl -i http://localhost:8080/api/v1/game/state \
  --oauth2-bearer "$PLAYER_TOKEN"
```

Отправить действие перемещения (`L`, `R`, `U` или `D`):

```bash
curl -i -X POST http://localhost:8080/api/v1/game/player/action \
  -H "Content-Type: application/json" \
  --oauth2-bearer "$PLAYER_TOKEN" \
  -d '{"move": "R"}'
```

## Установка Conan и сборка вне Docker (WSL/Linux)

`conanfile.txt` — это манифест зависимостей, его не устанавливают отдельно.
Сначала установите инструменты сборки и создайте отдельное Python-окружение
для Conan:

```bash
sudo apt update
sudo apt install -y build-essential cmake python3 python3-pip python3-venv
python3 -m venv .venv-conan
source .venv-conan/bin/activate
python -m pip install --upgrade pip
python -m pip install 'conan>=2,<3'
conan profile detect --force
```

Затем из корня репозитория (каталог с папкой `cpp/`) установите Boost,
сгенерируйте файлы Conan и соберите сервер:

```bash
mkdir -p build
cd build
conan install ../cpp --output-folder=. --build=missing -s build_type=Release
cmake -S ../cpp -B . \
  -DCMAKE_TOOLCHAIN_FILE=conan_toolchain.cmake \
  -DCMAKE_BUILD_TYPE=Release
cmake --build . --parallel
```

Чтобы установить и запустить Python-часть вне контейнера, создайте окружение
`.venv` в корне репозитория, установите зависимости из `requirements.txt`,
настройте `database_url.txt` и запускайте сервер с подходящими путями к
собранному C++-бинарному файлу, `cpp/data/config.json` и `cpp/static`.

## Проверки и API

```bash
.venv/bin/python -m unittest discover -s tests -t . -v
```

Тесты БД используют SQLite в памяти и не требуют PostgreSQL. Панель содержит
виджеты **Latency**, **Traffic**, **Errors** и **Saturation**, использует
Matplotlib для графиков. API: `/api/health`, `/api/dashboard`,
`/api/charts/{latency|traffic|errors|saturation}.png`; Swagger доступен по
`/docs`.
