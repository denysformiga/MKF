<p align="center">
  <img src="../src/apps/res/icons/mkf-light/apps/64/io.github.denysformiga.mkf.svg" width="96" alt="MKF">
</p>

# MKF: Mouse, Keyboard & Files

**MKF** junta dois apps em um só. Ele faz o que o [Deskflow](https://github.com/deskflow/deskflow)
faz (um único mouse e teclado controlando vários computadores, como um KVM sem
vídeo) e também o que um app de envio de arquivos pela rede local como o
[LocalSend](https://localsend.org) faz, só que sem janela nem botão de enviar:
você copia arquivos em um computador e cola no outro.

- Leve o mouse para a tela do outro computador e continue usando o mesmo
  teclado e mouse.
- Copie texto em um computador e cole no outro.
- **Copie arquivos e pastas** no Explorer (Windows) ou no Finder (Mac) e cole com
  Ctrl+V / Cmd+V no outro computador. Funciona nos dois sentidos, com arquivos
  de qualquer tamanho.
- **Envie arquivos para o celular Android** pelo botão direito do mouse, e do
  celular para o computador pelo menu Compartilhar.
- **Escolha o que cada botão do mouse faz**: copiar, colar, desfazer, um
  atalho seu e outras ações.
- **Use o microfone do Mac no PC**: no Meet, no Teams ou ditando com Win+H.
- **Ligue o PC pelo celular**, de casa ou de qualquer lugar, e veja se ele está
  ligado, dormindo ou desligado.

Tudo passa direto pela rede local, criptografado, sem nuvem e sem servidor de
terceiros.

## Como funciona o copiar e colar de arquivos

1. Selecione arquivos ou pastas e copie (Ctrl+C no Explorer, Cmd+C no Finder).
2. Leve o mouse para o outro computador e abra a pasta de destino no Explorer
   ou no Finder.
3. Cole (Ctrl+V ou Cmd+V). Uma janelinha no canto da tela mostra o progresso, a
   velocidade e o tempo restante, com um botão para cancelar.

Detalhes:

- Vale sempre a cópia mais recente: se você copiar alguma coisa no próprio
  computador depois, o Ctrl+V / Cmd+V volta a colar normalmente.
- Se a conexão cair no meio, a transferência continua de onde parou.
- Colar texto em caixas de texto (renomear um arquivo, a busca do Explorer ou
  do Finder) continua funcionando normalmente.
- Os arquivos vão por uma conexão própria (porta do MKF + 2, por padrão
  24802), então arquivos grandes não travam o mouse.
- A conexão usa TLS com os mesmos certificados e a mesma lista de
  computadores confiáveis que o MKF já usa para o mouse e o teclado.

## Celular Android

O app MKF para Android (Android 10 ou mais novo) troca arquivos e texto com os
computadores, sem cabo e sem nuvem:

- **Do computador para o celular:** clique com o botão direito em arquivos ou
  pastas e escolha **Enviar para → Celular (MKF)** no Windows (no Windows 11,
  em "Mostrar mais opções"), ou **Serviços → Enviar para o celular (MKF)** no
  Finder. Eles chegam na pasta **Download** do celular.
- **Do celular para o computador:** em qualquer app, toque em **Compartilhar**
  e escolha o computador (cada computador pareado aparece com o seu ícone). Os
  arquivos vão para a pasta **Downloads** do computador; um texto vai para a
  área de transferência dele.
- **Copiou no computador, cola no celular:** o texto ou a imagem que você
  copia no PC ou no Mac já fica pronto para colar no celular, sem tocar em
  nada (desligue em "Colar aqui o que eu copiar no computador", no app).
  Arquivos copiados aparecem numa notificação: toque nela para baixá-los na
  pasta **Download**. Se o celular estava com a tela apagada, ele recebe o que
  foi copiado nos últimos 10 minutos assim que a tela ligar.
- **Copiou no celular, cola no computador:** o Android não deixa nenhum app ler
  sozinho o que você copia, então é um toque:
  - puxe as configurações rápidas e toque no botão **Copiar no PC** (na
    primeira vez, adicione-o pelo lápis das configurações rápidas);
  - ou, com um texto selecionado, toque em **Copiar no computador** no menu
    que aparece sobre ele;
  - ou use **Enviar área de transferência** na notificação do MKF.

  Um texto vai para a área de transferência de todos os computadores
  conectados; uma imagem ou um arquivo pergunta para qual computador vai e é
  salvo na pasta **Downloads** dele.

### Copiar do celular sem tocar (opcional)

Dá para o texto que você copia no celular ir sozinho para o computador, sem
instalar outro app. O MKF lê o registro do sistema (onde o Android anota que
algo foi copiado) e, nessa hora, abre por um instante uma janela invisível para
ler o que foi copiado. Para isso ele precisa de duas permissões que só se dão
uma vez, pelo computador:

1. No celular, ative as **Opções do desenvolvedor** (Configurações → Sobre o
   telefone → toque 7 vezes em **Número da versão**) e, dentro delas, a
   **Depuração USB**.
2. Ligue o celular no computador pelo cabo, aceite a pergunta "Permitir
   depuração USB?" e rode no computador (com o
   [adb](https://developer.android.com/tools/releases/platform-tools)):

   ```
   adb shell pm grant io.github.denysformiga.mkf android.permission.READ_LOGS
   adb shell appops set io.github.denysformiga.mkf SYSTEM_ALERT_WINDOW allow
   adb shell settings put secure clipboard_show_access_notifications 0
   ```

   O último comando é opcional: ele tira o aviso "MKF colou da sua área de
   transferência" que o Android mostraria a cada cópia.
3. No app MKF, ligue **Mandar ao computador o que eu copiar aqui**. O Android
   pergunta se o MKF pode acessar os registros do dispositivo: toque em
   **Permitir**.

As permissões ficam até você desinstalar o app; depois disso a Depuração USB
pode ser desligada. Depois de reiniciar o celular, o Android pergunta de novo
(só enquanto o MKF está na tela): toque na notificação **Cópia automática do
celular pausada** e em **Permitir**. Funciona para texto; imagens e arquivos
continuam com um toque.

O que gerenciadores de senha copiam (marcado por eles como privado) não vai
para o celular.

Para parear: com o MKF aberto no computador e o celular no mesmo Wi-Fi, abra o
app e toque em **Parear** no computador encontrado. Os dois mostram o mesmo
código de 6 dígitos; confirme no computador. Se o computador não aparecer, use
"Adicionar pelo endereço" com o IP dele.

O app só fica conectado enquanto a tela do celular está ligada, então quase não
gasta bateria. O que for enviado com a tela apagada chega quando você ligar a
tela. Se o computador ainda não tiver chegado em 24 horas, o envio é descartado.

## Microfone do Mac no PC

Se o PC não tem microfone, o MKF empresta o do Mac: quando um app do PC (Meet,
Teams, o ditado do Windows com Win+H…) começa a gravar, o MKF liga o microfone
do Mac e manda o som para o PC; uns segundos depois que o app para de gravar,
ele desliga de novo. O Mac usa o microfone que estiver ativo nele (o interno ou
o de um fone) com a redução de ruído e de eco do próprio macOS.

Para isso o PC precisa de um "cabo de áudio virtual", o **VB-Cable** (gratuito):

1. Baixe o VB-Cable em [vb-audio.com/Cable](https://vb-audio.com/Cable/),
   extraia o zip, clique com o botão direito em `VBCABLE_Setup_x64.exe` →
   **Executar como administrador** → **Install Driver**, e reinicie o PC.
2. Pronto: o MKF encontra o cabo e deixa o **"CABLE Output"** como microfone
   padrão do Windows (só na primeira vez; depois você pode mudar). Nos apps que
   escolhem o microfone por conta própria, escolha "CABLE Output".
3. Na primeira vez que o microfone for emprestado, o Mac pergunta se o MKF pode
   usar o microfone: permita.

Enquanto o microfone está emprestado, o Mac mostra o indicador laranja de
microfone em uso.

## Ligar o PC pelo celular (Wake-on-LAN)

No app do celular, cada computador mostra se está **Ligado**, **Dormindo** ou
**Desligado** e tem o botão **Ligar**:

- **Em casa:** o botão acorda o computador direto pelo Wi-Fi. O endereço MAC
  vem do próprio computador (placa de rede com cabo); dá para mudar em
  **Detalhes**.
- **Fora de casa:** o celular precisa de uma **ponte**, um computador da sua
  casa com o [Tailscale](https://tailscale.com) que recebe o pedido e acorda o
  PC na rede local. O status de fora de casa vem pelo Tailscale (instale-o
  também no PC).
- **Ponte desligada:** se ela estiver numa tomada inteligente, o MKF avisa e
  mostra o botão **Abrir Smart Life** (ou Google Home / Alexa, o que estiver
  instalado). Ligue a tomada lá: o MKF espera a ponte iniciar e acorda o PC
  sozinho, mesmo com o app fechado, e avisa numa notificação quando o PC
  ligar. O computador da ponte precisa ligar sozinho quando recebe energia
  (opção da BIOS, algo como "AC Power Recovery" ou "Power On AC").
  Opcional: com uma conta de desenvolvedor da Tuya (que pede um plano de
  teste renovável), o próprio MKF liga a tomada, com um toque só.

O caminho inverso também: com o computador ligado e conectado, os botões
**Dormir** e **Hibernar** colocam ele para dormir ou hibernar (depois de uma
confirmação). "Hibernar" só aparece num Windows com a hibernação ativada; no
Mac só existe "Dormir". Só celulares pareados conseguem pedir isso, e funciona
também fora de casa pelo Tailscale.

Antes de dormir ou desligar, o MKF do computador avisa os celulares
conectados. Se o celular estava com a tela apagada nessa hora, ele mostra
"Sem resposta" com o horário em que viu o computador pela última vez.

### Instalar a ponte (Linux com systemd)

No computador-ponte, com o Tailscale já instalado e conectado:

```bash
curl -fsSL https://raw.githubusercontent.com/denysformiga/MKF/filecopy/relay/install.sh | sudo bash
```

O instalador mostra o **endereço** (IP do Tailscale) e o **código** da ponte.
Copie os dois para "Ligar o PC fora de casa" no app. A ponte liga sozinha com o
computador e só aceita pedidos que chegam pelo Tailscale com esse código.

### Tomada Tuya / Smart Life (opcional)

1. Crie uma conta em [platform.tuya.com](https://platform.tuya.com) e um
   projeto em **Cloud → Development → Create Cloud Project**, do tipo "Smart
   Home". Escolha o data center da sua conta do Smart Life; no Brasil
   normalmente é "Western America".
2. No projeto, abra **Devices → Link App Account** e leia o QR code com o app
   Smart Life (Eu → ícone de leitura no canto).
3. Copie para o app do MKF:
   - **Access ID** e **Access Secret**: na página do projeto ("Overview");
   - **Device ID**: na lista de dispositivos do projeto;
   - **Servidor**: `https://openapi.tuyaus.com` para Western America, ou
     `https://openapi.tuyaeu.com` para Europa.
4. Toque em **Testar tomada**: ele mostra o estado atual dela.

O plano gratuito da Tuya pode pedir renovação de tempos em tempos, feita no
próprio site.

### No PC

- O Wake-on-LAN precisa estar ativo na BIOS e na placa de rede (Gerenciador de
  Dispositivos → placa de rede → Gerenciamento de Energia e "Wake on Magic
  Packet"). Se outro app já acorda o seu PC, isso já está certo.
- Para poder ligar pelo celular, use **Hibernar** ou **Dormir** em vez de
  **Desligar**. Ao desligar, o Windows não deixa a placa de rede pronta para
  acordar, com ou sem a "Inicialização rápida" ([explicação da
  Microsoft](https://learn.microsoft.com/troubleshoot/windows-client/setup-upgrade-and-drivers/wake-on-lan-feature)).
- Algumas placas-mãe acordam mesmo desligadas, por conta própria. Costuma ser
  preciso desativar a "Inicialização rápida" (Opções de Energia → Escolher a
  função dos botões de energia) e, na BIOS, desativar "ErP Ready" e ativar
  "Power On By PCI-E" (nomes da ASUS).

## Botões do mouse

Para mouses sem programa próprio. No PC (o servidor), clique com o botão direito
no ícone do MKF e abra **Botões do mouse…** (também está no menu **Edit**).

- Dá para configurar os dois botões laterais, o clique da rodinha e o botão
  direito. O botão esquerdo não muda, para você sempre conseguir desfazer.
- Ações: copiar, colar, recortar, desfazer, refazer, selecionar tudo, Enter,
  Esc, Delete, voltar, avançar, abas, área de trabalho, ver janelas, captura de
  tela, controles de mídia e volume, um atalho personalizado ou nada.
- Apertando um botão em cima da janela, ela mostra qual é.
- Vale no PC e nos outros computadores. No Mac, `Ctrl` vira `Command`.
- Botões que o próprio mouse trata, como o de DPI, não chegam ao computador e
  não podem ser configurados.
- Um botão com ação deixa de fazer o que fazia antes.
- O Mac precisa do MKF 1.38.0 ou mais novo (a 1.37.0 só copia e cola).

## Ajustes

No computador principal (o do mouse e teclado), clique com o botão direito no
ícone do MKF e abra **Ajustes do MKF…** (também no menu **Edit**). Cada recurso
pode ser ligado ou desligado:

- copiar e colar de texto e imagens, e de arquivos;
- o app do celular, a área de transferência com ele, dormir/hibernar pelo
  celular e esquecer os celulares pareados;
- o microfone do Mac e manter a tela do outro computador ligada;
- o rastro do cursor e a cor dele (azul do MKF por padrão), o Esc segurado e os
  botões do mouse.

O Mac segue a escolha do rastro quando está na versão 1.39.0 ou mais nova.

## Ligar o MacBook pelo PC

No menu do ícone do MKF, **Ligar o MacBook** manda pela rede o pedido para o
Mac acordar. A opção aparece depois que o Mac se conectou uma vez. Ele precisa
estar dormindo (não desligado), na mesma rede e de preferência na tomada, com
**Despertar para acesso à rede** ligado.

## MacBook junto com o PC

Em **Ajustes do MKF… → Outros computadores**, no PC:

- **O Mac dorme quando este PC desligar, reiniciar ou suspender** (ligado de
  fábrica). Reiniciar o Windows também conta como desligar.
- **Manter o Mac acordado com a tampa fechada, se estiver na tomada**
  (desligado de fábrica). Na primeira vez o Mac pede a senha dele e cria uma
  regra que só permite desligar e religar o repouso
  (`/etc/sudoers.d/mkf-lid`; apague o arquivo para desfazer). Se o MKF for
  fechado à força, o Mac continua sem repousar até o MKF abrir de novo.
- **Avisar se o Mac responder na rede sem o MKF conectar**: depois de reiniciar,
  o Mac pode estar esperando a senha do FileVault. Precisa do **Login Remoto**
  ligado no Mac.

## Instalação

Baixe os instaladores na página de [Releases](https://github.com/denysformiga/MKF/releases).

**Windows:** instale o `.msi`. O MKF roda como serviço para funcionar também
na tela de login e nas janelas de administrador (UAC).

**Mac (Apple Silicon):** o melhor é gerar o `.dmg` no próprio Mac, com este
comando no Terminal. Ele também serve para atualizar:

```bash
curl -fsSL https://raw.githubusercontent.com/denysformiga/MKF/filecopy/deploy/mac/build-local.sh | bash
```

Na primeira vez, o script cria um certificado no chaveiro do Mac e assina o MKF
com ele (o macOS pede a senha: clique em **Sempre Permitir**). Assim as
permissões continuam valendo nas próximas versões. Quem puder rodar programas
na sua conta pode usar o mesmo certificado para assinar um app que herde essas
permissões.

Depois abra o `.dmg` e arraste o MKF para Aplicativos. Como o app não tem
assinatura da Apple:

1. Na primeira vez que abrir, o macOS vai bloquear. Vá em **Ajustes do Sistema
   → Privacidade e Segurança** e clique em **Abrir Mesmo Assim**.
2. Permita que o MKF controle o mouse e o teclado. No macOS 27.3 ou mais novo,
   em **Privacidade e Segurança → Ignorar Proteção do Sistema e dos Apps**,
   adicione o MKF com **+** e ligue **Controlar Todo o Mac e Todos os Apps**; no
   macOS anterior, em **Acessibilidade**.
3. Em **Privacidade e Segurança → Monitoramento de Entrada**, adicione o MKF.

Enquanto faltar a permissão, o MKF mostra esses passos e continua sozinho
quando ela for dada.

O `.dmg` das Releases não tem o certificado: a cada versão instalada por ele, é
preciso remover o MKF dessas listas e adicionar de novo.

Em **Settings**, a opção **Iniciar o MKF com o sistema** abre o app ao entrar
no Windows ou no Mac.

## Configuração

1. No computador que tem o teclado e o mouse, escolha **Servidor**. Nos
   outros, escolha **Cliente** e informe o nome ou o IP do servidor.
2. Na primeira conexão, confirme a impressão digital (fingerprint) do
   certificado quando o MKF pedir.
3. Em **Configure Server**, arraste os computadores para a posição em que estão
   na mesa.

### Telas de tamanhos diferentes

A grade do **Configure Server** só liga bordas inteiras. Para alinhar telas de
tamanhos diferentes (por exemplo, um notebook de 13" ao lado de um monitor de
43"), use um arquivo de configuração próprio, marcando em
**Settings → Use external config file**. Cada borda aceita um trecho, em
porcentagem, contado de cima para baixo:

```
section: screens
	PC:
	MacBook:
end

section: links
	PC:
		left(65,100) = MacBook
	MacBook:
		right = PC(65,100)
end
```

Nesse exemplo só os 35% de baixo da borda esquerda do monitor levam ao
MacBook, como se as duas telas estivessem alinhadas pela parte de baixo.

## Compatibilidade

- Copiar e colar arquivos: Windows 10/11 e macOS (Apple Silicon), nos dois
  sentidos, usando o Explorer e o Finder.
- Celular: Android 10 ou mais novo, com Windows e macOS.
- Mouse, teclado e texto: tudo o que o Deskflow 1.27 suporta, incluindo
  Linux. No Linux ainda não há copiar e colar de arquivos.
- A atualização automática está desligada, porque ela oferecia a versão oficial
  do Deskflow.

## Para desenvolvedores

- O copiar e colar de arquivos fica em [`src/lib/fileshare`](../src/lib/fileshare):
  - `FileShareService`: avisa o outro computador quando há arquivos copiados e
    faz o download quando você cola.
  - `Conn`: conexões TCP com TLS.
  - `Transfer`: lista de arquivos e envio por streaming, com retomada.
  - `PlatformWin` e `PlatformMac`: área de transferência (arquivos, texto e
    imagem) e atalho de colar em cada sistema.
  - `MicShare` e `AudioWin`/`AudioMac`: o microfone emprestado (o PC vê quando
    um app grava do "CABLE Output" e pede o microfone ao Mac, que manda PCM
    48 kHz mono pela mesma conexão TLS; o PC toca no "CABLE Input").
- O MKF no Windows roda elevado (como SYSTEM). Nesse modo ele não enxerga os
  arquivos que o Explorer coloca na área de transferência, então lê a lista
  com um processo auxiliar (`mkf-core --fileshare-clipboard-files`) que roda
  como o usuário logado.
- O celular fala com os computadores pelo `PhoneLink`
  ([`src/lib/fileshare/PhoneLink.cpp`](../src/lib/fileshare/PhoneLink.cpp)): busca
  por UDP na porta do MKF + 3 (24803), conexões TLS na porta + 2 (24802),
  pareamento com o certificado do celular guardado em `tls/trusted-phones`. O
  pedido de "Enviar para o celular" é um arquivo JSON na pasta `outbox` do MKF.
- O app Android fica em [`android/`](../android) (Kotlin + Jetpack Compose). A
  chave que assina o APK está no repositório para que toda versão possa
  atualizar a instalada; quem distribuir uma versão própria deve trocá-la.
- O GitHub Actions ([`build-installers.yml`](workflows/build-installers.yml))
  gera o `.msi` do Windows, o `.dmg` do Mac e o `.apk` do Android a cada envio.
  Uma tag `v*` publica os três numa release. Quando o GitHub não tem Mac livre,
  o `.dmg` pode ser gerado no próprio Mac com
  [`deploy/mac/build-local.sh`](../deploy/mac/build-local.sh).
- Para compilar localmente, siga as instruções de build do
  [Deskflow](https://github.com/deskflow/deskflow/wiki/Building): o processo é
  o mesmo.
- O ícone e as imagens do instalador são gerados por
  [`deploy/brand/make_brand.py`](../deploy/brand/make_brand.py).

## Créditos e licença

O MKF é um fork do [Deskflow](https://github.com/deskflow/deskflow), que por
sua vez descende do Synergy. Todo o compartilhamento de mouse, teclado e texto é
trabalho dos desenvolvedores do Deskflow e do Synergy. O MKF não é feito nem
endossado por eles.

O MKF é distribuído sob a mesma licença do Deskflow, a
[GPL 2.0 com a exceção do OpenSSL](../LICENSE). O código-fonte completo está
neste repositório.
