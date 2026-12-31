# 自建 HTTPS 中继

仅局域网调试不需要服务器。远程模式需要能访问的独立 HTTPS 入口，下面使用 TCP 9444。中继为单台设备服务，能处理画面、操作和日志内容，请使用你控制的服务器。

## 首次配对

在可信开发机的全新工具目录里运行下列命令，替换示例域名。可直接使用具有固定地址的服务器 IPv4。

```sh
python -B -m host.pair --server https://relay.example.org:9444
```

安装方式见[首次配置](setup.md)。默认保留局域网模式。此命令还会签发匹配该主机名或 IP 的服务证书。请勿把整份 private 复制到服务器。

| 位置 | 放置内容 |
|---|---|
| Switch | 程序与 private/sdcard 下的目录 |
| 操作电脑 | private/operator.json、private/bridge-ca.pem 以及局域网配对资料 |
| 中继 | host/nx.py 和 private/relay.json |
| TLS 入口 | private/server.pem、private/server.key |
| 仅开发机保管 | private/pki/ca.key、私有签名文件和完整配对备份 |

## 部署

在服务器的受限账户下使用 Python 3.10+。为账户配置只读的凭据和更新目录。下方是前台运行示例，中继仅监听本机回环地址。

```sh
python3 -I -B /opt/nxbridge/nx.py serve --config /etc/nxbridge/relay.json --port 18731 --releases /opt/nxbridge/releases
```

按 [NGINX 示例](../host/nginx-ip.conf.example) 设置入口。示例使用 `/etc/nxbridge/fullchain.pem` 和 `/etc/nxbridge/privkey.pem`，分别对应生成的 server.pem 和 server.key。保持回环端口私有，关闭请求内容日志，避免代理将请求体写到临时文件。配置检查通过后启动。需要 systemd 时可参考 [服务单元](../host/deploy/nxbridge.service)，按本机安装路径调整。不要并行启动两个后端服务。

在 Switch 探测页按 ZR 切换，或在已连接的局域网前台执行 `python -B -m host.lan cloud`。用 `python -B -m host.lab doctor --wait 10` 确认上线。切回局域网先启动 host.lan serve，再从公网前台运行 `python -B -m host.lan select`。只配置过纯局域网的设备没有公网服务，需要重新配对才能使用公网。

## 签名更新

将同一发行版本的 NXBridge.nro 和 manifest.txt 放进中继的 releases 目录，先替换 NRO，再替换清单。操作电脑也需要该版本的 manifest.txt。设备须在标准路径的 NXBridge 前台并支持 signed_update。运行以下命令后检查 state 为 completed，并复核 doctor 的版本和后台模块状态。

```sh
python -B -m host.lab upgrade --manifest manifest.txt --wait
python -B -m host.lab doctor
```

设备校验签名、大小和 SHA-256，只接受更高版本。自编译签名版请用[自己的开发密钥](build.md)。证书有效期与签名身份无关。服务证书有效期一年，到期前用原配对 CA 续签或安排重新配对。关闭服务不等于撤销已发出的配对资料。
