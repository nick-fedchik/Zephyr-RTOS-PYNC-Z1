# Zynq-7000 GEM: scope of patch 0011 / Межі патча 0011

[English](#english) · [Українською](#українською)

## English

**Decision.** Keep the `l2bench` receive path in the PYNQ-Z1 port. Do not
submit patch `0011` unchanged to Zephyr. Evaluate asynchronous transmit (TX)
separately: it does not require the receive (RX) path to recognize a
benchmark protocol.

**What the benchmark measures.** With its callback registered, `l2bench`
can inspect an incoming frame directly in the GEM DMA buffer, without first
allocating and filling a Zephyr `net_pkt`. The driver takes this path only
for frames at least 30 bytes long that occupy one DMA buffer descriptor and
have `0x88B5` at Ethernet header bytes 12–13. After the callback returns,
the driver returns the descriptor to GEM rather than passing the frame to
the network stack. The pointer is therefore borrowed only for the duration
of the callback. These measurements do not represent normal stack throughput.

**Why it stays local.** `0x88B5` is an EtherType for local experimental use,
not an identifier exclusive to `l2bench`. For example, a frame from another
experiment can match the driver's filter but fail the callback's `magic`
check. The callback then returns without processing it, yet the stack never
receives it. Conversely, a frame of the same protocol spanning two descriptors
takes the normal stack path. There is also a cache-coherency risk: with
`CONFIG_DCACHE`, the fast path explicitly invalidates only 64 bytes, whereas
echo mode copies the entire frame. For a longer frame, that invalidation
alone does not guarantee fresh payload data. This is a code-level concern,
not a report of observed corruption.

**Criterion for a future zero-copy RX proposal.** Frame delivery must not
depend on the benchmark EtherType or on how DMA splits a frame. A driver
could hand the buffer to the stack, ensure cache coherency over all received
bytes and recycle the buffer only when the last consumer releases it. Verify
delivery of unrelated experimental traffic, multi-descriptor frames and
payloads longer than 64 bytes with the data cache enabled.

## Українською

**Рішення.** Залишаємо шлях приймання `l2bench` у порту для PYNQ-Z1.
Патч `0011` у нинішньому вигляді не подаємо до Zephyr. Асинхронне
передавання (TX) оцінюємо окремо: для нього не потрібно, щоб драйвер
розпізнавав протокол бенчмарка під час приймання (RX).

**Що вимірює бенчмарк.** Коли обробник `l2bench` зареєстровано, він може
прочитати кадр безпосередньо з DMA-буфера GEM: драйвер не виділяє `net_pkt`
і не копіює туди дані. Цей шлях діє лише для кадрів завдовжки щонайменше
30 байтів, які займають один DMA-дескриптор і містять `0x88B5` у байтах
12–13 заголовка Ethernet. Після повернення з обробника драйвер віддає
дескриптор контролеру GEM, а не передає кадр мережевому стеку. Отже,
вказівник на буфер дійсний для обробника лише під час виклику. Такий тест
не вимірює пропускну здатність звичайного шляху через стек.

**Чому залишаємо цей код у порту.** EtherType `0x88B5` призначений для
локальних експериментів, а не виключно для `l2bench`. Наприклад, кадр іншого
експерименту може пройти фільтр драйвера, але не пройти перевірку поля
`magic` в обробнику. Обробник повернеться, не опрацювавши кадр, проте стек
його вже не отримає. І навпаки: кадр того самого протоколу, який займає два
дескриптори, піде звичайним шляхом. Є також ризик неузгодженості даних у
кеші: за ввімкненого `CONFIG_DCACHE` швидкий шлях явно інвалідує лише
64 байти, тоді як у режимі echo обробник копіює весь кадр. Для довшого
кадру самої цієї операції недостатньо, щоб гарантувати актуальність решти
даних. Це висновок з аналізу коду, а не зафіксований випадок пошкодження.

**Критерій для майбутньої пропозиції RX без копіювання.** Доставлення кадру
не має залежати від EtherType бенчмарка чи від поділу кадру між дескрипторами.
Драйвер може передавати буфер стеку, забезпечувати когерентність кешу для
всіх прийнятих байтів і повертати буфер контролеру лише після того, як його
звільнить останній споживач. Перевірити потрібно доставлення трафіку іншого
експерименту, кадрів у кількох дескрипторах і корисних даних завдовжки понад
64 байти за ввімкненого кешу даних.

**Code / Код:** [GEM RX filter and descriptor release / Фільтр RX і повернення дескриптора](../patches/0011-drivers-ethernet-xlnx-gem-async-tx-and-zerocopy-fastpath.patch#L183-L201)
· [`l2bench`: callback, `magic`, echo](../src/l2bench.c#L461-L499)
