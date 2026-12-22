# Servidor de partidas do SFxT

Um programa pequeno (Python 3, sem dependências) que faz o papel do servidor de salas da PSN para o online do port:

- quem cria um lobby ou procura uma Partida Ranqueada publica a sala com os atributos do próprio jogo;
- quem procura recebe as salas que passam nos filtros do jogo (o jogo escolhe e entra sozinho, como no Vita);
- na entrada, o servidor apresenta os dois jogadores e a luta vai direto entre eles;
- quando a rede não deixa a conexão direta (comum no 4G/5G), os pacotes da luta passam pelo servidor.

Porta: **UDP 3660**. No jogo: `servidor=IP` no `data/vitart_options.ini` (o APK já sai com o endereço do servidor oficial).

## Criar a VPS grátis (Oracle Cloud "Always Free")

1. Crie a conta em cloud.oracle.com. Ela pede cartão só para conferir a identidade; os recursos "Always Free" não
   são cobrados. **A região de casa escolhida no cadastro não muda depois** e as máquinas grátis só existem nela:
   escolha **Brazil East (São Paulo)** ou **Brazil Southeast (Vinhedo)**, perto dos jogadores.
2. Menu > Compute > Instances > **Create instance**.
   - Image: **Ubuntu** (22.04 ou 24.04).
   - Shape: **VM.Standard.E2.1.Micro** (marcada "Always Free"). A Ampere A1 também é grátis, mas costuma estar sem
     capacidade.
   - Networking: deixe a rede padrão, com **Assign a public IPv4 address** ligado.
   - Add SSH keys: **Generate a key pair for me** e baixe a chave privada (`.key`). Guarde: sem ela não dá para entrar.
   - Create. Quando ficar "Running", anote o **Public IP address**.
3. Abrir a porta na rede da Oracle: na página da instância, clique na **Virtual cloud network** > Security Lists >
   **Default Security List** > **Add Ingress Rules**:
   - Source CIDR `0.0.0.0/0`, IP Protocol **UDP**, Destination Port Range `3660`. Salve.

## Instalar o servidor na VPS

No PC, na pasta `sfxt-android/servidor` (PowerShell ou Git Bash), troque `CHAVE.key` e `IP`:

```
scp -i CHAVE.key sfxt_lobby.py sfxt-lobby.service instalar.sh ubuntu@IP:~
ssh -i CHAVE.key ubuntu@IP "sudo bash instalar.sh"
```

O script instala o serviço (sobe sozinho quando a VPS liga e reinicia se cair) e libera a porta no firewall do
Ubuntu da Oracle. No fim ele mostra o IP público.

## Conferir e acompanhar

```
ssh -i CHAVE.key ubuntu@IP "systemctl status sfxt-lobby"
ssh -i CHAVE.key ubuntu@IP "journalctl -u sfxt-lobby -f"
```

Para ver cada sala e busca no registro, troque no `sfxt-lobby.service` a linha `ExecStart` acrescentando `--log` e
rode `sudo systemctl daemon-reload && sudo systemctl restart sfxt-lobby`.

## Atualizar

```
scp -i CHAVE.key sfxt_lobby.py ubuntu@IP:~
ssh -i CHAVE.key ubuntu@IP "sudo install -m 644 sfxt_lobby.py /opt/sfxt-lobby/ && sudo systemctl restart sfxt-lobby"
```
