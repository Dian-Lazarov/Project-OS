#define NOMINMAX
#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <windows.h>

using namespace std;

// ==========================================
// Структури за паметта и процесите
// ==========================================

const int32_t MEM_SIZE = 2048; // Лимит на потребителската памет в думи
const int32_t MAX_EXT = 32;    // Максимален брой външни имена
const int32_t USER_RING = 1000000; // Кръгов буфер за потребителската конзола
const int32_t SYS_RING = 20;   // Буфер за системната конзола
const int32_t SYS_DEFAULT = 3; // Видими системни редове по подразбиране
const int32_t MAX_PROCS = 32;  // Максимален брой процеси

// Състояния на процеса
enum ProcessState {
	PS_NEW,
	PS_WAIT_MEM,
	PS_READY,
	PS_RUNNING,
	PS_BLOCKED_SEM,
	PS_BLOCKED_IN,
	PS_DONE
};

// Стратегии за диспечиране
enum PolicyType {
	PO_FIFO,
	PO_SJF,
	PO_RR
};

PolicyType current_policy = PO_FIFO;
int32_t current_quantum = 100; // Квант време по подразбиране (в брой инструкции)
int32_t last_rr_slot = 0;      // Показалец за кръговото обслужване (последно изпълняван слот)
int32_t cur_quantum_used = 0;  // Изпълнени инструкции от текущия квант

string PolicyStr() {
	switch (current_policy) {
	case PO_FIFO: return "fifo";
	case PO_SJF: return "sjf";
	case PO_RR: return "rr";
	default: return "-";
	}
}

// Видове външни имена
enum ExtKind {
	EK_SHARED = 1,
	EK_SEM = 2
};

// Вектор за превод на външните имена (xlat)
struct Xlat {
	ExtKind kind;
	int32_t idx; // Индекс в системната таблица
};

// ==========================================
// Системни таблици
// ==========================================
const int32_t MAX_SHARED = 64; // Максимален брой общи променливи
const int32_t MAX_SEMS = 64;   // Максимален брой семафори

// Запис в системната таблица на общите променливи
struct SharedEntry {
	string name;
	int32_t value = 0;
};

// Запис в системната таблица на семафорите
struct SemEntry {
	string name;
	int32_t value = 0;
	int32_t init_value = 0;
	bool initialized = false;
	vector<int> wait_q;      // Слотове на блокирани процеси (FIFO)
	vector<int32_t> holders; // PID-ове, придобили ресурс от семафора
};

vector<SharedEntry> SharedTab; // Таблица на общите променливи (shared)
vector<SemEntry> SemTab; // Таблица на семафорите (sem)
vector<int> InputQueue; // FIFO опашка на процесите, блокирани по вход (пази индекси на слотове)

// Премахва слот от дадена опашка (използва се при kill)
void RemoveFromQueue(vector<int>& q, int slot) {
	for (auto it = q.begin(); it != q.end(); ) {
		if (*it == slot) it = q.erase(it);
		else ++it;
	}
}

// Инициализация на системните таблици и опашки
void SysMemInit() {
	SharedTab.clear();
	SemTab.clear();
	InputQueue.clear();
}

// Свързване на обща променлива по име (намира съществуваща или създава нова със стойност 0)
int32_t LinkShared(const string& name) {
	for (size_t i = 0; i < SharedTab.size(); ++i) {
		if (SharedTab[i].name == name) {
			return static_cast<int32_t>(i);
		}
	}
	if (static_cast<int32_t>(SharedTab.size()) >= MAX_SHARED) {
		return -1; // Таблицата е пълна
	}
	SharedTab.push_back({ name, 0 });
	return static_cast<int32_t>(SharedTab.size() - 1);
}

// Свързване на семафор по име (намира съществуващ или създава нов)
int32_t LinkSem(const string& name) {
	for (size_t i = 0; i < SemTab.size(); ++i) {
		if (SemTab[i].name == name) {
			return static_cast<int32_t>(i);
		}
	}
	if (static_cast<int32_t>(SemTab.size()) >= MAX_SEMS) {
		return -1; // Таблицата е пълна
	}
	SemTab.push_back({ name, 0, 0, false, {}, {} });
	return static_cast<int32_t>(SemTab.size() - 1);
}

// Блок за управление на процес (PCB)
struct PCB {
	bool used = false; // Маркер дали слотът е свободен

	int32_t pid = 0;
	string module_name;
	ProcessState state = PS_NEW;

	// Съхранен контекст
	int32_t pc = 0, acc = 0, base = 0, limit = 0;

	// Информация за изпълнимия модул
	int32_t image_size = 0, entry = 0;

	// За планировчика
	int32_t priority = 1;
	int32_t est_time = 1000000;
	int32_t instr_count = 0;

	vector<Xlat> xlat;
	vector<int32_t> image; // Временно пази образеца преди заемане на памет

	string out_buf = "";      // Буфер за незавършен ред
	uint8_t utf8_lead = 0;    // Водещ байт при 2-байтова UTF-8 кирилица (0xD0/0xD1)
	int32_t blocked_sem = -1; // Индекс в SemTab при състояние PS_BLOCKED_SEM (-1 иначе)
};

// Глобална памет (модел на реалната памет)
vector<int32_t> Memory(MEM_SIZE, 0);

// Структура за свободен блок памет
struct FreeBlk {
	int32_t base;
	int32_t size;
};

// Стратегии за разпределяне на паметта
enum MemFitType {
	MF_FIRST,
	MF_BEST,
	MF_WORST
};

MemFitType current_memfit = MF_FIRST;

string MemFitStr() {
	switch (current_memfit) {
	case MF_FIRST: return "first";
	case MF_BEST:  return "best";
	case MF_WORST: return "worst";
	default:       return "-";
	}
}

const int32_t MAX_FREE = 64;
vector<FreeBlk> FreeB(MAX_FREE);
int32_t free_count = 0;

// Инициализация на паметта (един голям свободен блок)
void MemInit() {
	free_count = 1;
	FreeB[0].base = 0;
	FreeB[0].size = MEM_SIZE;
	fill(Memory.begin(), Memory.end(), 0);
}

// Разпределяне на паметта (first-fit, best-fit, worst-fit)
bool MemAlloc(int32_t size, int32_t& base) {
	if (size <= 0) return false;
	base = -1;
	int pick = -1;

	for (int i = 0; i < free_count; ++i) {
		if (FreeB[i].size < size) continue;

		if (current_memfit == MF_FIRST) {
			pick = i;
			break; // Първият достатъчно голям блок
		}
		else if (current_memfit == MF_BEST) {
			// Най-малкият достатъчно голям блок (минимален остатък)
			if (pick < 0 || FreeB[i].size < FreeB[pick].size) {
				pick = i;
			}
		}
		else if (current_memfit == MF_WORST) {
			// Най-големият свободен блок (максимален остатък)
			if (pick < 0 || FreeB[i].size > FreeB[pick].size) {
				pick = i;
			}
		}
	}

	if (pick < 0) return false; // Няма достатъчно голям свободен блок

	base = FreeB[pick].base;

	// Ако блокът е точно колкото ни трябва, го премахваме от списъка
	if (FreeB[pick].size == size) {
		for (int i = pick; i < free_count - 1; ++i) {
			FreeB[i] = FreeB[i + 1];
		}
		free_count--;
	}
	// Иначе намаляваме размера му и преместваме началото му напред
	else {
		FreeB[pick].base += size;
		FreeB[pick].size -= size;
	}

	return true;
}

// Освобождаване на паметта със сливане на съседните свободни блокове
void MemFree(int32_t base, int32_t size) {
	if (size <= 0 || base < 0 || base + size > MEM_SIZE) return;

	// Защита срещу двойно освобождаване / припокриване
	for (int i = 0; i < free_count; ++i) {
		int32_t fb_end = FreeB[i].base + FreeB[i].size;
		if (base < fb_end && base + size > FreeB[i].base) {
			return;
		}
	}

	if (free_count >= MAX_FREE) return;

	// 1. Намираме позицията за сортирано вмъкване по адрес
	int pos = free_count;
	for (int i = 0; i < free_count; ++i) {
		if (FreeB[i].base > base) {
			pos = i;
			break;
		}
	}

	// Отместваме елементите надясно и вмъкваме новия блок
	for (int i = free_count; i > pos; --i) {
		FreeB[i] = FreeB[i - 1];
	}
	FreeB[pos].base = base;
	FreeB[pos].size = size;
	free_count++;

	// 2. Сливане с десния съсед (ако краят на pos съвпада с началото на pos + 1)
	if (pos + 1 < free_count && FreeB[pos].base + FreeB[pos].size == FreeB[pos + 1].base) {
		FreeB[pos].size += FreeB[pos + 1].size;
		for (int i = pos + 1; i < free_count - 1; ++i) {
			FreeB[i] = FreeB[i + 1];
		}
		free_count--;
	}

	// 3. Сливане с левия съсед (ако краят на pos - 1 съвпада с началото на pos)
	if (pos > 0 && FreeB[pos - 1].base + FreeB[pos - 1].size == FreeB[pos].base) {
		FreeB[pos - 1].size += FreeB[pos].size;
		for (int i = pos; i < free_count - 1; ++i) {
			FreeB[i] = FreeB[i + 1];
		}
		free_count--;
	}
}

// Глобална таблица на процесите
vector<PCB> Procs(MAX_PROCS + 1); // Индексираме от 1 до 32
int32_t next_pid = 1;
int cur_slot = 0;       // Слотът на текущо изпълнявания процес
bool is_running = true; // Флаг за работа на виртуалната машина

// Намира свободен слот; при запълнена таблица преизползва най-стария завършил (PS_DONE) слот
int FindFreeSlot() {
	for (int i = 1; i <= MAX_PROCS; ++i) {
		if (!Procs[i].used) return i;
	}
	int oldest_done = 0;
	for (int i = 1; i <= MAX_PROCS; ++i) {
		if (Procs[i].used && Procs[i].state == PS_DONE) {
			if (oldest_done == 0 || Procs[i].pid < Procs[oldest_done].pid) {
				oldest_done = i;
			}
		}
	}
	return oldest_done;
}

// Намира индекс по даден PID
int FindSlotByPid(int32_t pid) {
	for (int i = 1; i <= MAX_PROCS; ++i) {
		if (Procs[i].used && Procs[i].pid == pid) return i;
	}
	return 0;
}

// Помощна функция за конвертиране на състояние в текст
string StateStr(ProcessState s) {
	switch (s) {
	case PS_NEW: return "нов";
	case PS_WAIT_MEM: return "чакащ памет";
	case PS_READY: return "готов";
	case PS_RUNNING: return "изпълняван";
	case PS_BLOCKED_SEM: return "блокиран (семафор)";
	case PS_BLOCKED_IN: return "блокиран (вход)";
	case PS_DONE: return "завършил";
	default: return "-";
	}
}

// =================================================================
// Управление на двете конзоли (системна + потребителска)
// =================================================================

class Console {
public:
	static HANDLE hOut;
	static HANDLE hIn;
	static WORD def_attr;
	static int org_y;
	static bool is_console;

	static int scr_w;
	static int scr_h;
	static int sys_rows;
	static int user_bottom;

	static vector<string> u_ring;
	static int u_head;
	static vector<string> sys_lines;
	static string line_buf;
	static bool paused;
	static int u_scroll; // Отместване при превъртане (0 = най-долу)
	static int ov_scroll; // Отместване при превъртане в Overlay изглед

	// Инициализация и проверка какво поддържа средата
	static void Init() {
		hOut = GetStdHandle(STD_OUTPUT_HANDLE);
		hIn = GetStdHandle(STD_INPUT_HANDLE);
		def_attr = 7;
		org_y = 0;
		u_head = 0;
		u_scroll = 0; // Нулираме скрола

		CONSOLE_SCREEN_BUFFER_INFO bi;
		// Проверка дали средата поддържа конзолен екран
		if (GetConsoleScreenBufferInfo(hOut, &bi)) {
			is_console = true;
			def_attr = bi.wAttributes;

			// Изравняваме размера на буфера с прозореца, за да съвпадат координатите
			COORD sz;
			sz.X = bi.srWindow.Right - bi.srWindow.Left + 1;
			sz.Y = bi.srWindow.Bottom - bi.srWindow.Top + 1;
			SetConsoleScreenBufferSize(hOut, sz);

			if (GetConsoleScreenBufferInfo(hOut, &bi)) {
				org_y = bi.srWindow.Top;
			}
		}
		else {
			is_console = false;
		}

		QueryScreenSize();
		user_bottom = scr_h - sys_rows - 2;
		if (user_bottom < 3) user_bottom = 3;

		u_head = 0;
		for (int i = 0; i < SYS_RING; ++i) sys_lines[i] = "";

		ScrClearAll();
		RepaintUser();
		DrawSeparator();
		DrawSysArea();
		DrawPrompt();
	}

	static void Done() {
		if (is_console) {
			ScrGoto(0, scr_h - 1);
		}
		cout << "\n";
	}

	static void QueryScreenSize() {
		scr_w = 80;
		scr_h = 25;
		if (!is_console) return;

		CONSOLE_SCREEN_BUFFER_INFO bi;
		if (GetConsoleScreenBufferInfo(hOut, &bi)) {
			scr_w = bi.srWindow.Right - bi.srWindow.Left + 1;
			scr_h = bi.srWindow.Bottom - bi.srWindow.Top + 1;
			org_y = bi.srWindow.Top;
		}
	}

	static void ScrGoto(int x, int y) {
		if (!is_console) return;
		COORD c = { static_cast<SHORT>(x), static_cast<SHORT>(org_y + y) };
		SetConsoleCursorPosition(hOut, c);
	}

	static void ScrClearLine(int y) {
		if (!is_console) return;
		COORD c = { 0, static_cast<SHORT>(org_y + y) };
		DWORD n;
		FillConsoleOutputCharacterA(hOut, ' ', scr_w, c, &n);
		FillConsoleOutputAttribute(hOut, def_attr, scr_w, c, &n);
	}

	static void ScrClearAll() {
		if (!is_console) return;
		COORD c = { 0, static_cast<SHORT>(org_y) };
		DWORD n;
		FillConsoleOutputCharacterA(hOut, ' ', scr_w * scr_h, c, &n);
		FillConsoleOutputAttribute(hOut, def_attr, scr_w * scr_h, c, &n);
	}

	static void ScrPut(int x, int y, const string& s) {
		if (!is_console) return;
		if (x < 0 || x >= scr_w || y < 0 || y >= scr_h) return;
		ScrGoto(x, y);
		int max_len = scr_w - x - 1;
		if (max_len > 0) {
			cout << s.substr(0, max_len);
			cout.flush();
		}
	}

	static void DrawPrompt() {
		if (!is_console) return;
		ScrClearLine(scr_h - 1);
		ScrPut(0, scr_h - 1, "> " + line_buf);
	}

	static void DrawSysArea() {
		if (!is_console) return;
		for (int i = 0; i < sys_rows; ++i) {
			ScrClearLine(user_bottom + 1 + i);
			ScrPut(0, user_bottom + 1 + i, sys_lines[SYS_RING - sys_rows + i]);
		}
	}

	static void DrawSeparator() {
		if (!is_console) return;
		string bar;
		if (paused && scr_w > 24) {
			bar = "--[ ПАУЗА ]" + string(scr_w - 12, '-');
		}
		else {
			bar = string(scr_w - 1, '-');
		}
		ScrClearLine(user_bottom);
		ScrPut(0, user_bottom, bar);
	}

	static void RepaintUser() {
		if (!is_console) return;

		// Ограничаваме максималното скролване до наличните редове в буфера
		int total_lines = (u_head < USER_RING) ? u_head : USER_RING;
		int max_scroll = total_lines - user_bottom;
		if (max_scroll < 0) max_scroll = 0;

		if (u_scroll > max_scroll) u_scroll = max_scroll;
		if (u_scroll < 0) u_scroll = 0;

		// Изчисляваме индекса на първия видим ред
		int first = (u_head > user_bottom) ? (u_head - user_bottom - u_scroll) : 0;
		if (first < 0) first = 0;

		for (int i = 0; i < user_bottom; ++i) {
			ScrClearLine(i);
			if (first + i < u_head) {
				ScrPut(0, i, u_ring[(first + i) % USER_RING]);
			}
		}

		// Добавяме индикатор в горния десен ъгъл, ако потребителят е скролнал нагоре
		if (u_scroll > 0) {
			string ind = "[Скрол: " + to_string(u_scroll) + "]";
			ScrPut(scr_w - ind.length() - 1, 0, ind);
		}
	}

	// Извежда ред в потребителската конзола
	static void UserLine(const string& s) {
		if (!is_console) {
			cout << s << "\n";
			return;
		}
		u_ring[u_head % USER_RING] = s;
		u_head++;
		u_scroll = 0; // Автоматично връщане най-долу при нов изход
		RepaintUser();
		DrawPrompt();
	}

	// Извежда съобщение в системната конзола с префикс [VM]
	static void SysMsg(const string& s) {
		if (!is_console) {
			cout << "[VM] " << s << "\n";
			return;
		}
		for (int i = 0; i <= SYS_RING - 2; ++i) {
			sys_lines[i] = sys_lines[i + 1];
		}
		sys_lines[SYS_RING - 1] = "[VM] " + s;
		DrawSysArea();
		DrawPrompt();
	}

	// Неблокиращо четене на символ от клавиатурата
	static bool ReadCharNB(char& c) {
		c = 0;
		if (!is_console) return false;
		INPUT_RECORD ir;
		DWORD n = 0;
		while (PeekConsoleInputA(hIn, &ir, 1, &n) && n > 0) {
			if (!ReadConsoleInputA(hIn, &ir, 1, &n)) return false;
			if (ir.EventType == KEY_EVENT && ir.Event.KeyEvent.bKeyDown) {
				WORD vk = ir.Event.KeyEvent.wVirtualKeyCode;
				char ch = ir.Event.KeyEvent.uChar.AsciiChar;

				// Прехващане на клавишите за скролване в ПОТРЕБИТЕЛСКАТА конзола
				if (overlay_buf.empty()) {
					if (vk == VK_PRIOR) { u_scroll += user_bottom - 1; RepaintUser(); continue; }
					if (vk == VK_NEXT) { u_scroll -= user_bottom - 1; RepaintUser(); continue; }
					if (vk == VK_UP) { u_scroll += 1; RepaintUser(); continue; }
					if (vk == VK_DOWN) { u_scroll -= 1; RepaintUser(); continue; }
				}
				else {
					// Ако СМЕ в Overlay режим, променяме ov_scroll и подаваме сигнал за преначертаване
					bool scrolled = false;
					if (vk == VK_PRIOR) { ov_scroll -= scr_h - 1; scrolled = true; }
					else if (vk == VK_NEXT) { ov_scroll += scr_h - 1; scrolled = true; }
					else if (vk == VK_UP) { ov_scroll -= 1; scrolled = true; }
					else if (vk == VK_DOWN) { ov_scroll += 1; scrolled = true; }

					if (scrolled) {
						c = 1; // Задаваме фиктивен символ, за да събудим OvShow()
						return true; // Връщаме true, за да се преначертае екранът
					}
				}

				// Връщаме нормален символ
				if (ch != 0) {
					c = ch;
					return true;
				}
			}
		}
		return false;
	}

	// Четене на цял ред от командния промпт без нарушаване на екрана
	static string ReadLineBlocking() {
		if (!is_console) {
			string s;
			getline(cin, s);
			return s;
		}
		line_buf = "";
		DrawPrompt();
		while (true) {
			char c;
			while (ReadCharNB(c)) {
				if (c == '\r' || c == '\n') {
					string res = line_buf;
					line_buf = "";
					DrawPrompt();
					return res;
				}
				else if (c == '\b' || c == 127) {
					if (!line_buf.empty()) line_buf.pop_back();
					DrawPrompt();
				}
				else if (c == 27) { // ESC изчиства реда
					line_buf = "";
					DrawPrompt();
				}
				else if (static_cast<unsigned char>(c) >= 32) {
					line_buf += c;
					DrawPrompt();
				}
			}
			Sleep(10);
		}
	}

	static vector<string> overlay_buf;

	// Изчиства буфера за пълноекранен изглед
	static void OvClear() {
		overlay_buf.clear();
	}

	// Добавя ред към пълноекранния изглед
	static void OvAdd(const string& s) {
		overlay_buf.push_back(s);
	}

	// Показва пълноекранния изглед, чака клавиш и възстановява конзолите
	static void OvShow() {
		if (!is_console) {
			for (const string& s : overlay_buf) cout << s << "\n";
			return;
		}

		ov_scroll = 0; // Нулираме скрола при всяко ново отваряне
		bool in_overlay = true;

		while (in_overlay) {
			ScrClearAll();

			// Изчисляваме максималното възможно скролване
			int total_lines = overlay_buf.size();
			int max_scroll = total_lines - (scr_h - 1);
			if (max_scroll < 0) max_scroll = 0;

			if (ov_scroll > max_scroll) ov_scroll = max_scroll;
			if (ov_scroll < 0) ov_scroll = 0;

			// Изчертаваме видимите редове
			for (int i = 0; i < scr_h - 1; ++i) {
				int buf_idx = i + ov_scroll;
				if (buf_idx < total_lines) {
					ScrPut(0, i, overlay_buf[buf_idx]);
				}
			}

			// Индикатор и подкана най-долу
			string prompt = "-- Натиснете Enter или Esc за изход";
			if (max_scroll > 0) {
				prompt += " | Скрол: " + to_string(ov_scroll) + "/" + to_string(max_scroll) + " (Стрелки / PgUp / PgDn)";
			}
			prompt += " --";
			ScrPut(0, scr_h - 1, prompt);

			// Изчакваме клавиш
			char c;
			while (!ReadCharNB(c)) {
				Sleep(20);
			}

			// Обработка на клавиши
			if (c == 27 || c == '\r' || c == '\n') { // Esc или Enter
				in_overlay = false;
			}
		}

		// Възстановяваме стандартния изглед на двете конзоли
		OvClear();
		ScrClearAll();
		RepaintUser();
		DrawSeparator();
		DrawSysArea();
		DrawPrompt();
	}
};

// Дефиниция на статичните променливи на класа Console
HANDLE Console::hOut = INVALID_HANDLE_VALUE;
HANDLE Console::hIn = INVALID_HANDLE_VALUE;
WORD Console::def_attr = 7;
int Console::org_y = 0;
bool Console::is_console = false;
int Console::scr_w = 80;
int Console::scr_h = 25;
int Console::sys_rows = SYS_DEFAULT;
int Console::user_bottom = 20;
vector<string> Console::u_ring(USER_RING, "");
int Console::u_head = 0;
vector<string> Console::sys_lines(SYS_RING, "");
string Console::line_buf = "";
bool Console::paused = false;
vector<string> Console::overlay_buf;
int Console::u_scroll = 0;
int Console::ov_scroll = 0;

// ==========================================
// Loader и зареждане в паметта
// ==========================================
class Loader {
public:
	// Функция за четене на .vmx модул и валидация
	static bool LoadModule(const string& filename, PCB& pcb) {
		ifstream file(filename, ios::binary);
		if (!file.is_open()) {
			Console::SysMsg("Грешка: Файлът " + filename + " не може да бъде отворен!");
			return false;
		}

		// Помощна ламбда функция за четене на една 32-битова дума (little-endian)
		auto readWord = [&file](int32_t& word) -> bool {
			return file.read(reinterpret_cast<char*>(&word), sizeof(int32_t)).good();
			};

		int32_t magic, version, flags, image_size, entry, ext_count;

		// 1. Четене на заглавието (думи 0-5)
		if (!readWord(magic) || !readWord(version) || !readWord(flags) ||
			!readWord(image_size) || !readWord(entry) || !readWord(ext_count)) {
			Console::SysMsg("Грешка: Непълен или повреден хедър.");
			return false;
		}

		// 2. Проверки по т. 4.2
		int32_t expected_magic = 'V' | ('M' << 8) | ('X' << 16) | ('1' << 24);
		if (magic != expected_magic) {
			Console::SysMsg("Грешка: Невалидна сигнатура (очаква се VMX1).");
			return false;
		}

		if (version != 1) {
			Console::SysMsg("Грешка: Неподдържана версия.");
			return false;
		}

		if (image_size <= 0 || image_size > MEM_SIZE) {
			Console::SysMsg("Грешка: Невалиден общ размер на модула: " + to_string(image_size) + " думи.");
			return false;
		}

		if (entry < 0 || entry >= image_size) {
			Console::SysMsg("Грешка: Невалидна входна точка (entry).");
			return false;
		}

		if (ext_count < 0 || ext_count > MAX_EXT) {
			Console::SysMsg("Грешка: Невалиден брой външни имена: " + to_string(ext_count));
			return false;
		}

		// 3. Копиране на образеца на модула (image)
		pcb.image.resize(image_size);
		for (int32_t i = 0; i < image_size; ++i) {
			if (!readWord(pcb.image[i])) {
				Console::SysMsg("Грешка: Файлът е твърде къс (липсват данни за образеца).");
				return false;
			}
		}

		// 4. Четене и валидация на таблицата с външни имена
		struct RawExt {
			ExtKind kind;
			string name;
		};
		vector<RawExt> raw_exts;
		raw_exts.reserve(ext_count);

		for (int32_t k = 0; k < ext_count; ++k) {
			int32_t kind, len;
			if (!readWord(kind) || !readWord(len)) {
				Console::SysMsg("Грешка: Отрязана таблица с външни имена.");
				return false;
			}

			if (kind != 1 && kind != 2) {
				Console::SysMsg("Грешка: Невалиден вид външно име: " + to_string(kind));
				return false;
			}

			if (len <= 0 || len > 64) {
				Console::SysMsg("Грешка: Невалидна дължина на външно име: " + to_string(len));
				return false;
			}

			string ext_name = "";
			for (int32_t i = 0; i < len; ++i) {
				int32_t char_word;
				if (!readWord(char_word)) {
					Console::SysMsg("Грешка: Отрязано име в таблицата.");
					return false;
				}
				ext_name += static_cast<char>(char_word & 0xFF);
			}

			raw_exts.push_back({ (kind == 1) ? EK_SHARED : EK_SEM, ext_name });
		}

		// 5. Свързване по име със системните таблици и изграждане на вектора xlat
		size_t old_shared_sz = SharedTab.size();
		size_t old_sem_sz = SemTab.size();

		pcb.xlat.clear();
		pcb.xlat.reserve(raw_exts.size());
		for (const auto& re : raw_exts) {
			int32_t sys_idx = -1;
			if (re.kind == EK_SHARED) {
				sys_idx = LinkShared(re.name);
				if (sys_idx < 0) {
					SharedTab.resize(old_shared_sz);
					SemTab.resize(old_sem_sz);
					pcb.xlat.clear();
					Console::SysMsg("Грешка: Системната таблица за общи променливи е пълна (MAX_SHARED).");
					return false;
				}
			}
			else {
				sys_idx = LinkSem(re.name);
				if (sys_idx < 0) {
					SharedTab.resize(old_shared_sz);
					SemTab.resize(old_sem_sz);
					pcb.xlat.clear();
					Console::SysMsg("Грешка: Системната таблица за семафори е пълна (MAX_SEMS).");
					return false;
				}
			}
			pcb.xlat.push_back({ re.kind, sys_idx });
		}

		pcb.image_size = image_size;
		pcb.entry = entry;
		pcb.module_name = filename;

		return true;
	}

	// Симулация на заемане на памет за 1 процес (Ниво А)
	static bool AllocateAndStart(PCB& pcb, bool silent_wait = false) {
		// Разпределяне на паметта
		int32_t allocated_base;

		// Опит за заемане на памет
		if (!MemAlloc(pcb.image_size, allocated_base)) {
			pcb.state = PS_WAIT_MEM;
			if (!silent_wait) {
				Console::SysMsg("[" + to_string(pcb.pid) + "] " + pcb.module_name + ": недостатъчна памет - чака");
			}
			return false;
		}

		// Копиране на образеца в реалната памет
		for (int32_t i = 0; i < pcb.image_size; ++i) {
			Memory[allocated_base + i] = pcb.image[i];
		}

		// Инициализиране на регистрите
		pcb.base = allocated_base;
		pcb.limit = allocated_base + pcb.image_size - 1;
		pcb.pc = pcb.base + pcb.entry;
		pcb.acc = 0;
		pcb.state = PS_READY;

		Console::SysMsg("[" + to_string(pcb.pid) + "] " + pcb.module_name + " стартиран, " +
			to_string(pcb.image_size) + " думи, " + "база " + to_string(pcb.base));

		// Освобождаване на временния буфер
		pcb.image.clear();

		return true;
	}
};

// Помощна функция за стартиране на чакащите процеси при наличие на свободна памет
void RetryWaiting() {
	vector<int> waiting;
	for (int i = 1; i <= MAX_PROCS; ++i) {
		if (Procs[i].used && Procs[i].state == PS_WAIT_MEM) {
			waiting.push_back(i);
		}
	}
	for (size_t i = 0; i < waiting.size(); ++i) {
		for (size_t j = i + 1; j < waiting.size(); ++j) {
			if (Procs[waiting[j]].pid < Procs[waiting[i]].pid) {
				int tmp = waiting[i];
				waiting[i] = waiting[j];
				waiting[j] = tmp;
			}
		}
	}
	for (int slot : waiting) {
		Loader::AllocateAndStart(Procs[slot], true);
	}
}

// ==========================================================
// Цикъл извличане-декодиране-изпълнение на инструкция
// ==========================================================
bool trace_on = false; // Глобален флаг за режима на трасиране
int32_t trace_pid = 0; // 0 = всички процеси, иначе конкретен PID

class CPU {
public:
	// Функция за проверка дали инструкцията изисква операнд
	static bool HasOperand(int32_t op) {
		return (op >= 0x11 && op <= 0x14) || // LDA, STA, LDS, STS
			(op >= 0x20 && op <= 0x24) || // ADD, SUB, MUL, DIV, MOD
			(op >= 0x30 && op <= 0x37) || // EQ, NE, LT, LE, GT, GE, AND, OR
			(op >= 0x40 && op <= 0x42) || // JMP, JZ, JNZ
			(op == 0x60 || op == 0x62 || op == 0x63); // SEMINIT, WAIT, SIGNAL
	}

	// Връща текстовото име на инструкцията
	static string MnemOf(int32_t op) {
		switch (op) {
		case 0x00: return "HALT";   case 0x11: return "LDA";    case 0x12: return "STA";
		case 0x13: return "LDS";    case 0x14: return "STS";    case 0x20: return "ADD";
		case 0x21: return "SUB";    case 0x22: return "MUL";    case 0x23: return "DIV";
		case 0x24: return "MOD";    case 0x25: return "NEG";    case 0x30: return "EQ";
		case 0x31: return "NE";     case 0x32: return "LT";     case 0x33: return "LE";
		case 0x34: return "GT";     case 0x35: return "GE";     case 0x36: return "AND";
		case 0x37: return "OR";     case 0x38: return "NOT";    case 0x40: return "JMP";
		case 0x41: return "JZ";     case 0x42: return "JNZ";    case 0x50: return "IN";
		case 0x51: return "OUT";    case 0x52: return "OUTC";   case 0x60: return "SEMINIT";
		case 0x62: return "WAIT";   case 0x63: return "SIGNAL";
		default: return "???";
		}
	}

	// Преобразува Unicode код на кирилица (и основни знаци) към Windows-1251
	static char UnicodeToCP1251(int32_t cp) {
		if (cp >= 0x0410 && cp <= 0x044F) {
			return static_cast<char>(0xC0 + (cp - 0x0410)); // А..Я, а..я
		}
		if (cp == 0x0401) return static_cast<char>(0xA8); // Ё
		if (cp == 0x0451) return static_cast<char>(0xB8); // ё
		if (cp == 0x2013) return static_cast<char>(0x96); // –
		if (cp == 0x2014) return static_cast<char>(0x97); // —
		if (cp == 0x2116) return static_cast<char>(0xB9); // №
		return '?';
	}

	// Ако има чакащ байт 0xD0/0xD1 без UTF-8 продължение, го записва като CP1251 ('Р' или 'С')
	static void FlushPendingLead(PCB& pcb) {
		if (pcb.utf8_lead != 0) {
			pcb.out_buf += static_cast<char>(pcb.utf8_lead);
			pcb.utf8_lead = 0;
		}
	}

	// Извежда незавършения буфер на процеса в потребителската конзола
	static void FlushOutBuf(PCB& pcb) {
		FlushPendingLead(pcb);
		if (!pcb.out_buf.empty()) {
			Console::UserLine("[" + to_string(pcb.pid) + "] " + pcb.out_buf);
			pcb.out_buf = "";
		}
	}

	// Предупреждение, ако процесът приключи/бъде убит докато държи семафор (т. 7.5)
	static void WarnIfHoldingSemaphores(int32_t pid, const string& reason) {
		string held_names;
		for (size_t i = 0; i < SemTab.size(); ++i) {
			for (int32_t hpid : SemTab[i].holders) {
				if (hpid == pid) {
					if (!held_names.empty()) held_names += ", ";
					held_names += SemTab[i].name;
					break;
				}
			}
		}
		if (!held_names.empty()) {
			Console::SysMsg("Предупреждение: [" + to_string(pid) + "] " + reason +
				", докато държи семафор(и): " + held_names + " (остават заети!)");
		}
	}

	// Функция за обработка на грешки по време на изпълнение
	static void RuntimeError(PCB& pcb, const string& msg, int32_t pc_error) {
		int32_t offset = pc_error - pcb.base;
		FlushOutBuf(pcb);
		Console::SysMsg("[" + to_string(pcb.pid) + "] Грешка при изпълнение: " + msg + " (Отместване: " + to_string(offset) + ")");

		WarnIfHoldingSemaphores(pcb.pid, "прекратен с грешка");

		// Освобождаване на паметта
		MemFree(pcb.base, pcb.image_size);
		pcb.state = PS_DONE;
		RetryWaiting();
	}

	// Изпълнение на една единствена инструкция
	static bool ExecOne(PCB& pcb) {
		// 1. Извличане (Fetch): Проверка дали PC е в рамките на процеса
		if (pcb.pc < pcb.base || pcb.pc > pcb.limit) {
			RuntimeError(pcb, "PC е извън блока на процеса!", pcb.pc);
			return false;
		}

		// Запомняме адреса на инструкцията за трасирането
		int32_t orig_pc = pcb.pc;
		int32_t op = Memory[pcb.pc++];
		pcb.instr_count++;
		int32_t opd = 0;

		// 2. Декодиране (Decode): Извличане на операнд, ако е необходим
		if (HasOperand(op)) {
			if (pcb.pc > pcb.limit) {
				RuntimeError(pcb, "Липсващ операнд в края на блока!", orig_pc);
				return false;
			}
			opd = Memory[pcb.pc++];
		}

		// Режим на трасиране (всички процеси или само текущия)
		if (trace_on && (trace_pid == 0 || trace_pid == pcb.pid)) {
			stringstream ss;
			ss << "[" << pcb.pid << "] trace "
				<< right << setw(4) << (orig_pc - pcb.base) << ": "
				<< left << setw(7) << MnemOf(op) << " "
				<< right << setw(5) << opd
				<< "   ACC=" << pcb.acc;
			Console::UserLine(ss.str());
		}

		// Помощна функция за проверка дали адресът е извън блока на процеса
		auto getValidAddress = [&](int32_t offset) -> int32_t {
			if (offset < 0 || offset >= pcb.image_size) {
				RuntimeError(pcb, "Адресът е извън блока на процеса!", orig_pc);
				return -1;
			}
			return pcb.base + offset;
			};

		// 3. Изпълнение (Execute)
		int32_t addr, val;

		switch (op) {
		case 0x00: // HALT
			FlushOutBuf(pcb);
			WarnIfHoldingSemaphores(pcb.pid, "завърши");
			// Освобождаване на паметта
			MemFree(pcb.base, pcb.image_size);
			pcb.state = PS_DONE;
			Console::SysMsg("[" + to_string(pcb.pid) + "] завършен (" + to_string(pcb.instr_count) + " инструкции)");
			RetryWaiting();
			return false;

			// Работа с локална памет
		case 0x11: // LDA
			if ((addr = getValidAddress(opd)) == -1) return false;
			pcb.acc = Memory[addr];
			break;
		case 0x12: // STA
			if ((addr = getValidAddress(opd)) == -1) return false;
			Memory[addr] = pcb.acc;
			break;

			// Контрол и изпълнение на инструкциите за външни имена (LDS, STS, SEMINIT, WAIT, SIGNAL)
		case 0x13: case 0x14: case 0x60: case 0x62: case 0x63: {
			// Проверка: Невалиден индекс на външно име
			if (opd < 0 || opd >= static_cast<int32_t>(pcb.xlat.size())) {
				RuntimeError(pcb, "Невалиден индекс на външно име!", orig_pc);
				return false;
			}

			// Проверка на типовете: LDS и STS са само за общи променливи
			if ((op == 0x13 || op == 0x14) && pcb.xlat[opd].kind != EK_SHARED) {
				RuntimeError(pcb, (op == 0x13) ? "LDS върху семафор!" : "STS върху семафор!", orig_pc);
				return false;
			}

			// Проверка на типовете: SEMINIT, WAIT и SIGNAL са само за семафори
			if ((op == 0x60 || op == 0x62 || op == 0x63) && pcb.xlat[opd].kind != EK_SEM) {
				string m;
				if (op == 0x60) m = "SEMINIT върху променлива!";
				else if (op == 0x62) m = "WAIT върху променлива!";
				else m = "SIGNAL върху променлива!";
				RuntimeError(pcb, m, orig_pc);
				return false;
			}

			int32_t sys_idx = pcb.xlat[opd].idx;

			if (op == 0x13) { // LDS: зареждане на обща променлива в ACC
				if (sys_idx < 0 || sys_idx >= static_cast<int32_t>(SharedTab.size())) {
					RuntimeError(pcb, "Невалиден системен индекс за обща променлива!", orig_pc);
					return false;
				}
				pcb.acc = SharedTab[sys_idx].value;
			}
			else if (op == 0x14) { // STS: запис на ACC в обща променлива
				if (sys_idx < 0 || sys_idx >= static_cast<int32_t>(SharedTab.size())) {
					RuntimeError(pcb, "Невалиден системен индекс за обща променлива!", orig_pc);
					return false;
				}
				SharedTab[sys_idx].value = pcb.acc;
			}
			else if (op == 0x60) { // SEMINIT: презаписва стойността, пази wait_q и предупреждава при повторна инициализация
				if (sys_idx < 0 || sys_idx >= static_cast<int32_t>(SemTab.size())) {
					RuntimeError(pcb, "Невалиден системен индекс за семафор!", orig_pc);
					return false;
				}
				if (pcb.acc < 0) {
					RuntimeError(pcb, "Отрицателна начална стойност на семафор!", orig_pc);
					return false;
				}
				bool was_used = SemTab[sys_idx].initialized || !SemTab[sys_idx].wait_q.empty() || !SemTab[sys_idx].holders.empty();
				int32_t old_val = SemTab[sys_idx].value;

				SemTab[sys_idx].value = pcb.acc;
				SemTab[sys_idx].init_value = pcb.acc;
				SemTab[sys_idx].initialized = true;
				// Опашката wait_q остава непокътната (т. 7.5)

				if (was_used) {
					Console::SysMsg("Предупреждение: [" + to_string(pcb.pid) + "] презаписа семафор '" +
						SemTab[sys_idx].name + "' (" + to_string(old_val) + " -> " + to_string(pcb.acc) +
						", чакащи: " + to_string(SemTab[sys_idx].wait_q.size()) + ")");
				}
			}
			else if (op == 0x62) { // WAIT (P)
				if (sys_idx < 0 || sys_idx >= static_cast<int32_t>(SemTab.size())) {
					RuntimeError(pcb, "Невалиден системен индекс за семафор!", orig_pc);
					return false;
				}
				SemTab[sys_idx].value--;
				if (SemTab[sys_idx].value < 0) {
					int slot = FindSlotByPid(pcb.pid);
					pcb.state = PS_BLOCKED_SEM;
					pcb.blocked_sem = sys_idx;
					if (slot != 0) {
						SemTab[sys_idx].wait_q.push_back(slot);
					}
					Console::SysMsg("[" + to_string(pcb.pid) + "] блокиран от семафор '" + SemTab[sys_idx].name + "'");
					return false;
				}
				if (SemTab[sys_idx].value < SemTab[sys_idx].init_value) {
					SemTab[sys_idx].holders.push_back(pcb.pid);
				}
			}
			else if (op == 0x63) { // SIGNAL (V)
				if (sys_idx < 0 || sys_idx >= static_cast<int32_t>(SemTab.size())) {
					RuntimeError(pcb, "Невалиден системен индекс за семафор!", orig_pc);
					return false;
				}
				// Премахване на един запис от holders (приоритетно текущия PID, иначе най-стария)
				auto& h = SemTab[sys_idx].holders;
				bool removed = false;
				for (auto it = h.begin(); it != h.end(); ++it) {
					if (*it == pcb.pid) {
						h.erase(it);
						removed = true;
						break;
					}
				}
				if (!removed && !h.empty()) {
					h.erase(h.begin());
				}

				SemTab[sys_idx].value++;
				if (!SemTab[sys_idx].wait_q.empty()) {
					while (!SemTab[sys_idx].wait_q.empty()) {
						int woken = SemTab[sys_idx].wait_q.front();
						SemTab[sys_idx].wait_q.erase(SemTab[sys_idx].wait_q.begin());
						if (woken >= 1 && woken <= MAX_PROCS && Procs[woken].used && Procs[woken].state == PS_BLOCKED_SEM) {
							Procs[woken].state = PS_READY;
							Procs[woken].blocked_sem = -1;
							if (SemTab[sys_idx].value < SemTab[sys_idx].init_value) {
								SemTab[sys_idx].holders.push_back(Procs[woken].pid);
							}
							Console::SysMsg("[" + to_string(Procs[woken].pid) + "] деблокиран от семафор '" + SemTab[sys_idx].name + "'");
							break;
						}
					}
				}
			}
			break;
		}

				 // Аритметични операции
		case 0x20: // ADD
			if ((addr = getValidAddress(opd)) == -1) return false;
			pcb.acc += Memory[addr];
			break;
		case 0x21: // SUB
			if ((addr = getValidAddress(opd)) == -1) return false;
			pcb.acc -= Memory[addr];
			break;
		case 0x22: // MUL
			if ((addr = getValidAddress(opd)) == -1) return false;
			pcb.acc *= Memory[addr];
			break;
		case 0x23: // DIV
			if ((addr = getValidAddress(opd)) == -1) return false;
			val = Memory[addr];
			if (val == 0) {
				RuntimeError(pcb, "Деление на нула!", orig_pc);
				return false;
			}
			if (pcb.acc == INT32_MIN && val == -1) {
				RuntimeError(pcb, "Препълване при деление (INT32_MIN / -1)!", orig_pc);
				return false;
			}
			pcb.acc /= val;
			break;
		case 0x24: // MOD
			if ((addr = getValidAddress(opd)) == -1) return false;
			val = Memory[addr];
			if (val == 0) {
				RuntimeError(pcb, "Остатък при делител нула!", orig_pc);
				return false;
			}
			if (pcb.acc == INT32_MIN && val == -1) {
				pcb.acc = 0;
			}
			else {
				pcb.acc %= val;
			}
			break;
		case 0x25: // NEG
			if (pcb.acc == INT32_MIN) {
				RuntimeError(pcb, "Препълване при смяна на знак (NEG на INT32_MIN)!", orig_pc);
				return false;
			}
			pcb.acc = -pcb.acc;
			break;

			// Сравнения (Резултатът е 1 при истина и 0 при лъжа)
		case 0x30: // EQ
			if ((addr = getValidAddress(opd)) == -1) return false;
			pcb.acc = (pcb.acc == Memory[addr]) ? 1 : 0;
			break;
		case 0x31: // NE
			if ((addr = getValidAddress(opd)) == -1) return false;
			pcb.acc = (pcb.acc != Memory[addr]) ? 1 : 0;
			break;
		case 0x32: // LT
			if ((addr = getValidAddress(opd)) == -1) return false;
			pcb.acc = (pcb.acc < Memory[addr]) ? 1 : 0;
			break;
		case 0x33: // LE
			if ((addr = getValidAddress(opd)) == -1) return false;
			pcb.acc = (pcb.acc <= Memory[addr]) ? 1 : 0;
			break;
		case 0x34: // GT
			if ((addr = getValidAddress(opd)) == -1) return false;
			pcb.acc = (pcb.acc > Memory[addr]) ? 1 : 0;
			break;
		case 0x35: // GE
			if ((addr = getValidAddress(opd)) == -1) return false;
			pcb.acc = (pcb.acc >= Memory[addr]) ? 1 : 0;
			break;

			// Логически операции
		case 0x36: // AND
			if ((addr = getValidAddress(opd)) == -1) return false;
			pcb.acc = ((pcb.acc != 0) && (Memory[addr] != 0)) ? 1 : 0;
			break;
		case 0x37: // OR
			if ((addr = getValidAddress(opd)) == -1) return false;
			pcb.acc = ((pcb.acc != 0) || (Memory[addr] != 0)) ? 1 : 0;
			break;
		case 0x38: // NOT
			pcb.acc = (pcb.acc == 0) ? 1 : 0;
			break;

			// Преходи (Операндът m е отместване спрямо началото на модула)
		case 0x40: // JMP (Безусловен преход)
			if ((addr = getValidAddress(opd)) == -1) return false;
			pcb.pc = addr;
			break;
		case 0x41: // JZ (Преход, ако ACC == 0)
			if (pcb.acc == 0) {
				if ((addr = getValidAddress(opd)) == -1) return false;
				pcb.pc = addr;
			}
			break;
		case 0x42: // JNZ (Преход, ако ACC != 0)
			if (pcb.acc != 0) {
				if ((addr = getValidAddress(opd)) == -1) return false;
				pcb.pc = addr;
			}
			break;

			// Вход / Изход
		case 0x50: { // IN: блокира процеса по вход и го поставя във входната опашка
			FlushOutBuf(pcb);
			int slot = FindSlotByPid(pcb.pid);
			pcb.state = PS_BLOCKED_IN;
			if (slot != 0) {
				InputQueue.push_back(slot);
			}
			Console::SysMsg("[" + to_string(pcb.pid) + "] блокиран по вход (въведете: input <число>)");
			return false; // Освобождава процесора за останалите готови процеси
		}
		case 0x51: // OUT (Извежда десетично число)
			FlushPendingLead(pcb);
			pcb.out_buf += to_string(pcb.acc);
			if (pcb.out_buf.size() >= 256) {
				FlushOutBuf(pcb);
			}
			break;
		case 0x52: { // OUTC
			int32_t code = pcb.acc;

			if (code == 10 || code == 13) {
				FlushPendingLead(pcb);
				Console::UserLine("[" + to_string(pcb.pid) + "] " + pcb.out_buf);
				pcb.out_buf = "";
				break;
			}
			else if (code > 255) {
				FlushPendingLead(pcb);
				pcb.out_buf += UnicodeToCP1251(code);
			}
			else if (code < -128) {
				FlushPendingLead(pcb);
				pcb.out_buf += "?";
			}
			else {
				uint8_t b = static_cast<uint8_t>(code & 0xFF);
				bool handled = false;

				if (pcb.utf8_lead != 0) {
					if (b >= 0x80 && b <= 0xBF) {
						int32_t cp = ((pcb.utf8_lead & 0x1F) << 6) | (b & 0x3F);
						pcb.out_buf += UnicodeToCP1251(cp);
						pcb.utf8_lead = 0;
						handled = true;
					}
					else {
						FlushPendingLead(pcb);
					}
				}

				if (!handled) {
					if (b == 0xD0 || b == 0xD1) {
						pcb.utf8_lead = b;
					}
					else if ((b >= 32 && b < 127) || b >= 0xC0 ||
						b == 0xA8 || b == 0xB8 || b == 0xB9 || b == 0x96 || b == 0x97) {
						pcb.out_buf += static_cast<char>(b);
					}
					else if (b == 9) {
						pcb.out_buf += "    ";
					}
					else {
						pcb.out_buf += "?";
					}
				}
			}

			if (pcb.out_buf.size() >= 256) {
				FlushOutBuf(pcb);
			}
			break;
		}

		default:
			// Проверка: Невалиден код на операция
			RuntimeError(pcb, "Невалиден код на операция: 0x" + [](int32_t code) {
				stringstream stream;
				stream << hex << code;
				return stream.str();
				}(op), orig_pc);
			return false;
		}
		return true;
	}

	// Проверка дали има поне един готов процес
	static bool HasReady() {
		for (int i = 1; i <= MAX_PROCS; ++i) {
			if (Procs[i].used && Procs[i].state == PS_READY) return true;
		}
		return false;
	}

	// Помощна функция: намира следващия готов процес според стратегията
	static int PickNext() {
		// За RR: кръгово сканиране след последния изпълняван слот
		if (current_policy == PO_RR) {
			for (int i = 1; i <= MAX_PROCS; ++i) {
				int idx = (last_rr_slot + i) % MAX_PROCS;
				if (idx == 0) idx = MAX_PROCS; // Индекси от 1 до 32

				if (Procs[idx].used && Procs[idx].state == PS_READY) {
					return idx;
				}
			}
			return 0;
		}

		// За FIFO и SJF: търсене на екстремум
		int best = 0;
		for (int i = 1; i <= MAX_PROCS; ++i) {
			if (Procs[i].used && Procs[i].state == PS_READY) {
				if (best == 0) {
					best = i;
				}
				else if (current_policy == PO_FIFO) {
					if (Procs[i].pid < Procs[best].pid) best = i;
				}
				else if (current_policy == PO_SJF) {
					if (Procs[i].est_time < Procs[best].est_time) best = i;
				}
			}
		}
		return best;
	}

	// Изпълнява порция инструкции и управлява контекста
	static void RunSlice() {
		if (cur_slot == 0) {
			cur_slot = PickNext();
			cur_quantum_used = 0;
			if (cur_slot == 0) return; // Няма готови процеси

			// Обновяваме кръговия показалец само при реално диспечиране
			if (current_policy == PO_RR) {
				last_rr_slot = cur_slot;
			}
		}

		// Проверка дали процесът все още е валиден
		if (!Procs[cur_slot].used || (Procs[cur_slot].state != PS_READY && Procs[cur_slot].state != PS_RUNNING)) {
			cur_slot = 0;
			cur_quantum_used = 0;
			return;
		}

		Procs[cur_slot].state = PS_RUNNING;
		int n = 0;
		int slice_limit = 300; // Лимит за отзивчивост на конзолата

		if (current_policy == PO_RR) {
			int rem = current_quantum - cur_quantum_used;
			if (rem < 0) rem = 0;
			if (rem < slice_limit) slice_limit = rem;
		}

		while (n < slice_limit && Procs[cur_slot].used && Procs[cur_slot].state == PS_RUNNING) {
			if (!ExecOne(Procs[cur_slot])) {
				break; // Процесът приключва, блокира или дава грешка
			}
			n++;
			cur_quantum_used++;
		}

		// Управление на превключването на контекста след края на цикъла
		if (Procs[cur_slot].used && Procs[cur_slot].state == PS_RUNNING) {
			Procs[cur_slot].state = PS_READY;
			if (current_policy == PO_RR && cur_quantum_used >= current_quantum) {
				// При изтичане на кванта превключваме веднага към следващия процес в кръга
				cur_slot = PickNext();
				cur_quantum_used = 0;
				if (cur_slot != 0) {
					last_rr_slot = cur_slot;
				}
			}
		}
		else {
			// Процесът е блокирал, завършил или дал грешка
			cur_slot = 0;
			cur_quantum_used = 0;
		}
	}
};

// Прехвърля подканата за вход към следващия валиден чакащ процес (т. 7.5)
void NotifyNextInputWaiter() {
	while (!InputQueue.empty()) {
		int s = InputQueue.front();
		if (s >= 1 && s <= MAX_PROCS && Procs[s].used && Procs[s].state == PS_BLOCKED_IN) {
			Console::SysMsg("Подканата за вход преминава към [" + to_string(Procs[s].pid) + "] " +
				Procs[s].module_name + " (въведете: input <число>)");
			return;
		}
		InputQueue.erase(InputQueue.begin());
	}
}

// ==========================================
// Външен компилатор (LinklangCompiler.exe)
// ==========================================
string compiler_path = "LinklangCompiler.exe";

// Ако изходът на компилатора е в UTF-8, го преобразува към Windows-1251 за конзолата
string UTF8ToCP1251IfNeeded(const string& s) {
	bool has_non_ascii = false;
	for (unsigned char ch : s) {
		if (ch >= 0x80) { has_non_ascii = true; break; }
	}
	if (!has_non_ascii) return s;

	int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
	if (wlen <= 0) return s; // Вече е в Windows-1251

	wstring ws(wlen, L'\0');
	MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), static_cast<int>(s.size()), &ws[0], wlen);

	int clen = WideCharToMultiByte(1251, 0, ws.c_str(), wlen, nullptr, 0, nullptr, nullptr);
	if (clen <= 0) return s;

	string out(clen, '\0');
	WideCharToMultiByte(1251, 0, ws.c_str(), wlen, &out[0], clen, nullptr, nullptr);
	return out;
}

// Чете аргумент от потока (поддържа пътища в кавички "...")
bool ReadArg(istringstream& iss, string& out) {
	iss >> ws;
	if (iss.eof()) return false;
	if (iss.peek() == '"') {
		iss.get();
		getline(iss, out, '"');
		return true;
	}
	return static_cast<bool>(iss >> out);
}

// Стартира външния компилатор без да нарушава конзолата, подава stdin_data и прихваща stdout/stderr
bool RunExternalCompiler(const string& cmd_line, const string& stdin_data, string& captured_out, DWORD& exit_code) {
	captured_out.clear();
	exit_code = 1;

	SECURITY_ATTRIBUTES sa = {};
	sa.nLength = sizeof(SECURITY_ATTRIBUTES);
	sa.bInheritHandle = TRUE;

	HANDLE hOutRead = nullptr, hOutWrite = nullptr;
	if (!CreatePipe(&hOutRead, &hOutWrite, &sa, 0)) {
		return false;
	}
	SetHandleInformation(hOutRead, HANDLE_FLAG_INHERIT, 0);

	HANDLE hInRead = nullptr, hInWrite = nullptr;
	if (!CreatePipe(&hInRead, &hInWrite, &sa, 0)) {
		CloseHandle(hOutRead);
		CloseHandle(hOutWrite);
		return false;
	}
	SetHandleInformation(hInWrite, HANDLE_FLAG_INHERIT, 0);

	STARTUPINFOA si = {};
	si.cb = sizeof(STARTUPINFOA);
	si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
	si.hStdOutput = hOutWrite;
	si.hStdError = hOutWrite;
	si.hStdInput = hInRead;
	si.wShowWindow = SW_HIDE;

	PROCESS_INFORMATION pi = {};
	vector<char> cmd_buf(cmd_line.begin(), cmd_line.end());
	cmd_buf.push_back('\0');

	BOOL ok = CreateProcessA(
		nullptr,
		cmd_buf.data(),
		nullptr,
		nullptr,
		TRUE,
		CREATE_NO_WINDOW,
		nullptr,
		nullptr,
		&si,
		&pi
	);

	// Родителят затваря краищата, използвани от дъщерния процес
	CloseHandle(hOutWrite);
	CloseHandle(hInRead);

	if (!ok) {
		CloseHandle(hOutRead);
		CloseHandle(hInWrite);
		return false;
	}

	// Подаваме автоматично името на файла и команда за изход към stdin на компилатора
	if (!stdin_data.empty()) {
		DWORD written = 0;
		WriteFile(hInWrite, stdin_data.c_str(), static_cast<DWORD>(stdin_data.size()), &written, nullptr);
	}
	CloseHandle(hInWrite); // Затварянето подава EOF, за да не може компилаторът да увисне

	char buf[512];
	DWORD bytes_read = 0;
	while (ReadFile(hOutRead, buf, sizeof(buf) - 1, &bytes_read, nullptr) && bytes_read > 0) {
		buf[bytes_read] = '\0';
		captured_out += buf;
	}

	WaitForSingleObject(pi.hProcess, INFINITE);
	GetExitCodeProcess(pi.hProcess, &exit_code);

	CloseHandle(hOutRead);
	CloseHandle(pi.hProcess);
	CloseHandle(pi.hThread);
	return true;
}

// Процедура, обработваща въведената команда в системния промпт
void ProcessCommand(const string& line) {
	if (line.empty()) return;

	istringstream iss(line);
	string cmd;
	iss >> cmd;

	if (cmd == "quit" || cmd == "exit") {
		is_running = false; // Спираме главния цикъл
		return;
	}

	else if (cmd == "run") {
		string filename;
		if (!(iss >> filename)) {
			Console::SysMsg("Употреба: run <module.vmx> [prio=N] [time=N]");
			return;
		}

		// Четене на допълнителните параметри за време и приоритет
		int prio = 1;
		int time = 1000000;
		string token;
		while (iss >> token) {
			string lower_tok = token;
			for (char& c : lower_tok) c = tolower(c);

			if (lower_tok.find("prio=") == 0) {
				try { prio = stoi(lower_tok.substr(5)); }
				catch (...) {}
				if (prio < 1) prio = 1;
			}
			else if (lower_tok.find("time=") == 0) {
				try { time = stoi(lower_tok.substr(5)); }
				catch (...) {}
				if (time < 1) time = 1;
			}
		}

		// Проверка за разширение
		if (filename.find(".vmx") == string::npos) filename += ".vmx";

		int slot = FindFreeSlot();
		if (slot == 0) {
			Console::SysMsg("Грешка: Няма свободни слотове за процеси (MAX_PROCS достигнат).");
			return;
		}

		// Инициализация на новия PCB
		Procs[slot] = PCB();
		Procs[slot].used = true;
		Procs[slot].pid = next_pid;
		Procs[slot].module_name = filename;
		Procs[slot].state = PS_NEW;
		Procs[slot].priority = prio;
		Procs[slot].est_time = time;

		// Опит за зареждане
		if (Loader::LoadModule(filename, Procs[slot])) {
			next_pid++; // Увеличаваме PID само при успешно зареждане на модула
			// Сменя състоянието на PS_READY
			Loader::AllocateAndStart(Procs[slot]);
		}
		else {
			Procs[slot].used = false; // Освобождаваме слота при грешка
		}
	}

	else if (cmd == "policy") {
		string arg;
		iss >> arg;
		for (char& c : arg) c = tolower(c);

		if (arg == "fifo") current_policy = PO_FIFO;
		else if (arg == "sjf") current_policy = PO_SJF;
		else if (arg == "rr") current_policy = PO_RR;
		else {
			Console::SysMsg("Употреба: policy fifo|sjf|rr");
			return;
		}

		// При смяна на стратегията освобождаваме процесора веднага
		cur_quantum_used = 0;
		cur_slot = 0;
		last_rr_slot = 0; // Нулираме кръговия показалец
		Console::SysMsg("Стратегия за диспечиране: " + arg);
	}

	else if (cmd == "quantum") {
		int32_t q;
		if (iss >> q && q > 0) {
			current_quantum = q;
			Console::SysMsg("Квантът е зададен на: " + to_string(current_quantum) + " инструкции.");
		}
		else {
			Console::SysMsg("Употреба: quantum <n> (където n > 0)");
		}
	}

	else if (cmd == "kill") {
		int32_t pid;
		if (!(iss >> pid)) {
			Console::SysMsg("Употреба: kill <pid>");
			return;
		}
		int slot = FindSlotByPid(pid);
		if (slot == 0) {
			Console::SysMsg("Не е намерен процес с PID " + to_string(pid));
			return;
		}

		// 1. Проверка за вече завършил процес ПРЕДИ да му сменим състоянието
		if (Procs[slot].state == PS_DONE) {
			Procs[slot].used = false;
			Console::SysMsg("Процес [" + to_string(pid) + "] вече е завършил (слотът е освободен).");
			return;
		}

		// 2. Извеждане на незавършения буфер и чистене на временния образ
		CPU::FlushOutBuf(Procs[slot]);
		CPU::WarnIfHoldingSemaphores(Procs[slot].pid, "прекратен с kill");
		Procs[slot].image.clear();

		// 3. Освобождаване на паметта (ако процесът е заемал блок)
		if (Procs[slot].state != PS_WAIT_MEM && Procs[slot].state != PS_NEW) {
			MemFree(Procs[slot].base, Procs[slot].image_size);
		}

		// 4. Премахване от опашките на блокираните
		if (Procs[slot].state == PS_BLOCKED_SEM && Procs[slot].blocked_sem >= 0 &&
			Procs[slot].blocked_sem < static_cast<int32_t>(SemTab.size())) {
			int32_t sidx = Procs[slot].blocked_sem;
			RemoveFromQueue(SemTab[sidx].wait_q, slot);
			if (SemTab[sidx].value < 0) {
				SemTab[sidx].value++;
			}
			Procs[slot].blocked_sem = -1;
		}
		else if (Procs[slot].state == PS_BLOCKED_IN) {
			bool was_front = (!InputQueue.empty() && InputQueue.front() == slot);
			RemoveFromQueue(InputQueue, slot);
			if (was_front) {
				NotifyNextInputWaiter();
			}
		}

		// 5. Освобождаване на слота и процесора
		Procs[slot].state = PS_DONE;
		Procs[slot].used = false;
		if (slot == cur_slot) {
			cur_slot = 0;
			cur_quantum_used = 0;
		}

		Console::SysMsg("Процес [" + to_string(pid) + "] беше принудително прекратен.");
		RetryWaiting();
	}

	else if (cmd == "killall") {
		string target;
		iss >> target;

		// Помощна ламбда: нормализира път/име (малки букви, '/' вместо '\' и разширение .vmx)
		auto normName = [](string s) -> string {
			for (char& c : s) {
				if (c == '\\') c = '/';
				else c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
			}
			if (!s.empty() && s.find(".vmx") == string::npos) s += ".vmx";
			return s;
			};

		string target_norm = normName(target);
		bool target_has_path = (target_norm.find('/') != string::npos);

		int killed = 0;
		bool input_front_removed = false;

		for (int slot = 1; slot <= MAX_PROCS; ++slot) {
			if (!Procs[slot].used || Procs[slot].state == PS_DONE) continue;

			// Филтриране по модул, ако е подаден аргумент
			if (!target.empty()) {
				string mod_norm = normName(Procs[slot].module_name);
				bool match = (mod_norm == target_norm);
				if (!match && !target_has_path) {
					size_t pos = mod_norm.find_last_of('/');
					string base_name = (pos == string::npos) ? mod_norm : mod_norm.substr(pos + 1);
					match = (base_name == target_norm);
				}
				if (!match) continue;
			}

			// 1. Извеждане на незавършения буфер, предупреждение за държани семафори и чистене на image
			CPU::FlushOutBuf(Procs[slot]);
			CPU::WarnIfHoldingSemaphores(Procs[slot].pid, "прекратен с killall");
			Procs[slot].image.clear();

			// 2. Освобождаване на паметта (ако процесът е заемал блок)
			if (Procs[slot].state != PS_WAIT_MEM && Procs[slot].state != PS_NEW) {
				MemFree(Procs[slot].base, Procs[slot].image_size);
			}

			// 3. Премахване от опашките на блокираните
			if (Procs[slot].state == PS_BLOCKED_SEM && Procs[slot].blocked_sem >= 0 &&
				Procs[slot].blocked_sem < static_cast<int32_t>(SemTab.size())) {
				int32_t sidx = Procs[slot].blocked_sem;
				RemoveFromQueue(SemTab[sidx].wait_q, slot);
				if (SemTab[sidx].value < 0) {
					SemTab[sidx].value++;
				}
				Procs[slot].blocked_sem = -1;
			}
			else if (Procs[slot].state == PS_BLOCKED_IN) {
				if (!InputQueue.empty() && InputQueue.front() == slot) {
					input_front_removed = true;
				}
				RemoveFromQueue(InputQueue, slot);
			}

			// 4. Освобождаване на слота и процесора
			Procs[slot].state = PS_DONE;
			Procs[slot].used = false;
			if (slot == cur_slot) {
				cur_slot = 0;
				cur_quantum_used = 0;
			}
			killed++;
		}

		if (killed == 0) {
			if (target.empty()) {
				Console::SysMsg("Няма активни процеси за прекратяване.");
			}
			else {
				Console::SysMsg("Няма активни процеси от модул '" + target + "'.");
			}
			return;
		}

		if (target.empty()) {
			Console::SysMsg("Прекратени са всички активни процеси (" + to_string(killed) + ").");
		}
		else {
			Console::SysMsg("Прекратени са " + to_string(killed) + " процес(а) от модул '" + target + "'.");
		}

		// Еднократно прехвърляне на входната подкана и събуждане на чакащи за памет процеси
		if (input_front_removed) {
			NotifyNextInputWaiter();
		}
		RetryWaiting();
	}

	else if (cmd == "proc" || cmd == "ps") {
		// Показва всички процеси на цял екран
		Console::OvClear();
		Console::OvAdd("Таблица на процесите");
		Console::OvAdd("");
		Console::OvAdd(" PID  Модул                  Състояние             Време  Приоритет");
		Console::OvAdd(" --------------------------------------------------------------------");

		for (int i = 1; i <= MAX_PROCS; ++i) {
			if (Procs[i].used) {
				stringstream ss;
				ss << right << setw(4) << Procs[i].pid << "  "
					<< left << setw(24) << Procs[i].module_name
					<< left << setw(20) << StateStr(Procs[i].state)
					<< right << setw(7) << Procs[i].est_time << "  "
					<< right << setw(9) << Procs[i].priority;
				Console::OvAdd(ss.str());
			}
		}
		Console::OvAdd("");
		Console::OvAdd(" Стратегия: " + PolicyStr());
		Console::OvShow();
	}

	else if (cmd == "ready") {
		Console::OvClear();
		Console::OvAdd("Опашка на готовите процеси (подредена спрямо стратегията)");
		Console::OvAdd("");

		if (cur_slot != 0 && Procs[cur_slot].used && (Procs[cur_slot].state == PS_READY || Procs[cur_slot].state == PS_RUNNING)) {
			Console::OvAdd(" Държи процесора: [" + to_string(Procs[cur_slot].pid) + "] " + Procs[cur_slot].module_name);
		}
		else {
			Console::OvAdd(" Държи процесора: никой");
		}
		Console::OvAdd("");

		vector<int> q;
		for (int i = 1; i <= MAX_PROCS; ++i) {
			if (Procs[i].used && i != cur_slot && (Procs[i].state == PS_READY || Procs[i].state == PS_RUNNING)) {
				q.push_back(i);
			}
		}

		// Сортиране на опашката точно както я вижда диспечерът
		for (size_t i = 0; i < q.size(); ++i) {
			for (size_t j = i + 1; j < q.size(); ++j) {
				bool swap = false;
				if (current_policy == PO_FIFO) {
					if (Procs[q[j]].pid < Procs[q[i]].pid) swap = true;
				}
				else if (current_policy == PO_SJF) {
					if (Procs[q[j]].est_time < Procs[q[i]].est_time) swap = true;
				}
				else if (current_policy == PO_RR) {
					// Подредба спрямо кръговия показалец last_rr_slot
					int dist_i = (q[i] - last_rr_slot + MAX_PROCS) % MAX_PROCS;
					if (dist_i == 0) dist_i = MAX_PROCS;
					int dist_j = (q[j] - last_rr_slot + MAX_PROCS) % MAX_PROCS;
					if (dist_j == 0) dist_j = MAX_PROCS;
					if (dist_j < dist_i) swap = true;
				}
				if (swap) {
					int tmp = q[i]; q[i] = q[j]; q[j] = tmp;
				}
			}
		}

		if (q.empty()) {
			Console::OvAdd(" Опашката е празна.");
		}
		else {
			Console::OvAdd(" #   PID  Модул             Приоритет  Очаквано време");
			Console::OvAdd(" ----------------------------------------------------");
			for (size_t i = 0; i < q.size(); ++i) {
				int p = q[i];
				stringstream ss;
				ss << right << setw(2) << (i + 1) << "  "
					<< right << setw(3) << Procs[p].pid << "  "
					<< left << setw(16) << Procs[p].module_name << "  "
					<< right << setw(7) << Procs[p].priority << "  "
					<< right << setw(13) << Procs[p].est_time;
				Console::OvAdd(ss.str());
			}
		}

		Console::OvAdd("");
		Console::OvAdd(" Стратегия: " + PolicyStr());
		Console::OvShow();
	}

	else if (cmd == "trace") {
		string arg;
		iss >> arg;

		if (arg == "on") {
			trace_on = true;
			trace_pid = 0;
			Console::SysMsg("Трасирането е включено за всички процеси.");
		}
		else if (arg == "off") {
			trace_on = false;
			Console::SysMsg("Трасирането е изключено.");
		}
		else if (!arg.empty()) {
			try {
				int32_t p = stoi(arg);
				if (p <= 0) {
					Console::SysMsg("Употреба: trace on|off|<pid> (където pid > 0)");
					return;
				}
				trace_pid = p;
				trace_on = true;
				Console::SysMsg("Трасирането е включено за процес " + to_string(trace_pid));
			}
			catch (...) {
				Console::SysMsg("Употреба: trace on|off|<pid>");
			}
		}
		else {
			Console::SysMsg("Употреба: trace on|off|<pid>");
		}
	}

	else if (cmd == "pause") {
		Console::paused = true;
		Console::DrawSeparator(); // Преначертава разделителната линия, за да покаже --[ ПАУЗА ]--
		Console::SysMsg("Системата е на пауза.");
	}

	else if (cmd == "resume") {
		Console::paused = false;
		Console::DrawSeparator(); // Възстановява стандартната разделителна линия
		Console::SysMsg("Изпълнението е възобновено.");
	}

	else if (cmd == "memfit") {
		string arg;
		iss >> arg;
		for (char& c : arg) c = tolower(c);

		if (arg == "first") current_memfit = MF_FIRST;
		else if (arg == "best") current_memfit = MF_BEST;
		else if (arg == "worst") current_memfit = MF_WORST;
		else {
			Console::SysMsg("Употреба: memfit first|best|worst");
			return;
		}
		Console::SysMsg("Стратегия за разпределяне на паметта: " + arg);
	}

	else if (cmd == "mem") {
		struct MemSeg {
			int32_t base;
			int32_t size;
			bool is_free;
			int32_t pid;
			string name;
		};

		vector<MemSeg> segs;
		int32_t used_mem = 0;

		// 1. Събираме всички заети блокове на активни процеси
		for (int i = 1; i <= MAX_PROCS; ++i) {
			if (Procs[i].used &&
				Procs[i].state != PS_NEW &&
				Procs[i].state != PS_WAIT_MEM &&
				Procs[i].state != PS_DONE) {
				segs.push_back({ Procs[i].base, Procs[i].image_size, false, Procs[i].pid, Procs[i].module_name });
				used_mem += Procs[i].image_size;
			}
		}

		// 2. Събираме всички свободни блокове и изчисляваме метриките
		int32_t total_free = 0;
		int32_t max_free_blk = 0;
		for (int i = 0; i < free_count; ++i) {
			segs.push_back({ FreeB[i].base, FreeB[i].size, true, 0, "" });
			total_free += FreeB[i].size;
			if (FreeB[i].size > max_free_blk) {
				max_free_blk = FreeB[i].size;
			}
		}

		// 3. Сортираме сегментите по начален адрес
		for (size_t i = 0; i < segs.size(); ++i) {
			for (size_t j = i + 1; j < segs.size(); ++j) {
				if (segs[j].base < segs[i].base) {
					MemSeg tmp = segs[i];
					segs[i] = segs[j];
					segs[j] = tmp;
				}
			}
		}

		// 4. Изчисляване на външната фрагментация
		// Дял от свободната памет, който остава извън най-големия непрекъснат блок
		int32_t frag_words = (total_free > 0) ? (total_free - max_free_blk) : 0;
		double frag_pct = (total_free > 0) ? (100.0 * frag_words / total_free) : 0.0;

		Console::OvClear();
		Console::OvAdd("Карта на потребителската памет (MEM_SIZE = " + to_string(MEM_SIZE) + " думи)");
		Console::OvAdd("Стратегия за памет: " + MemFitStr());
		Console::OvAdd("");
		Console::OvAdd(" Адресна област      Размер  Състояние");
		Console::OvAdd(" ------------------------------------------------------------");

		for (const auto& s : segs) {
			stringstream ss;
			ss << " [" << right << setw(4) << s.base << " .. " << setw(4) << (s.base + s.size - 1) << "]  "
				<< right << setw(6) << s.size << "  ";
			if (s.is_free) {
				ss << "СВОБОДЕН";
			}
			else {
				ss << "Зает: [" << s.pid << "] " << s.name;
			}
			Console::OvAdd(ss.str());
		}

		Console::OvAdd("");
		Console::OvAdd(" Статистика:");
		Console::OvAdd("   Заета памет:           " + to_string(used_mem) + " думи");
		Console::OvAdd("   Свободна памет:        " + to_string(total_free) + " думи (в " + to_string(free_count) + " блока)");
		Console::OvAdd("   Най-голям свободен:    " + to_string(max_free_blk) + " думи");

		stringstream fss;
		fss << "   Външна фрагментация:   " << frag_words << " думи ("
			<< fixed << setprecision(1) << frag_pct << "%)";
		Console::OvAdd(fss.str());

		// Показване на чакащите за памет процеси (пряко доказателство за външна фрагментация)
		bool any_wait = false;
		for (int i = 1; i <= MAX_PROCS; ++i) {
			if (Procs[i].used && Procs[i].state == PS_WAIT_MEM) {
				if (!any_wait) {
					Console::OvAdd("");
					Console::OvAdd(" Чакащи памет процеси:");
					any_wait = true;
				}
				string note = (Procs[i].image_size <= total_free)
					? "  <-- ВЪНШНА ФРАГМЕНТАЦИЯ (общата свободна памет стига, но е накъсана)"
					: "  (недостатъчна обща свободна памет)";
				Console::OvAdd("   [" + to_string(Procs[i].pid) + "] " + Procs[i].module_name +
					" (иска " + to_string(Procs[i].image_size) + " думи)" + note);
			}
		}

		Console::OvShow();
	}

	else if (cmd == "sysmem") {
		Console::OvClear();
		Console::OvAdd("Системни таблици и свързване по име (xlat)");
		Console::OvAdd("");

		// Помощна ламбда: събира PID-овете на активните процеси, свързани към даден системен запис
		auto getUsers = [](ExtKind kind, int32_t sys_idx) -> vector<string> {
			vector<string> res;
			for (int i = 1; i <= MAX_PROCS; ++i) {
				if (!Procs[i].used || Procs[i].state == PS_DONE) continue;
				for (const auto& x : Procs[i].xlat) {
					if (x.kind == kind && x.idx == sys_idx) {
						res.push_back("[" + to_string(Procs[i].pid) + "]");
						break;
					}
				}
			}
			return res;
			};

		// Помощна ламбда: извежда реда с по максимум 6 активни процеса на ред
		auto addRowWithUsers = [](const string& prefix, const vector<string>& users) {
			if (users.empty()) {
				Console::OvAdd(prefix + "-");
				return;
			}
			string pad(prefix.size(), ' ');
			const size_t PER_LINE = 6;
			for (size_t start = 0; start < users.size(); start += PER_LINE) {
				string line;
				size_t end = (start + PER_LINE < users.size()) ? (start + PER_LINE) : users.size();
				for (size_t k = start; k < end; ++k) {
					if (k > start) line += ", ";
					line += users[k];
				}
				Console::OvAdd((start == 0 ? prefix : pad) + line);
			}
			};

		// 1. Таблица на общите променливи
		Console::OvAdd("Общи променливи (Shared): " + to_string(SharedTab.size()) + " / " + to_string(MAX_SHARED));
		if (SharedTab.empty()) {
			Console::OvAdd("  (няма регистрирани общи променливи)");
		}
		else {
			Console::OvAdd("  #  Име                      Стойност  Активни процеси");
			Console::OvAdd(" --------------------------------------------------------------");
			for (size_t i = 0; i < SharedTab.size(); ++i) {
				stringstream ss;
				ss << right << setw(3) << i << "  "
					<< left << setw(24) << SharedTab[i].name
					<< right << setw(8) << SharedTab[i].value << "  ";
				addRowWithUsers(ss.str(), getUsers(EK_SHARED, static_cast<int32_t>(i)));
			}
		}

		Console::OvAdd("");

		// 2. Таблица на семафорите
		Console::OvAdd("Семафори (Sem): " + to_string(SemTab.size()) + " / " + to_string(MAX_SEMS));
		if (SemTab.empty()) {
			Console::OvAdd("  (няма регистрирани семафори)");
		}
		else {
			Console::OvAdd("  #  Име                      Стойност  Иниц.  Опашка  Активни процеси");
			Console::OvAdd(" ----------------------------------------------------------------------");
			for (size_t i = 0; i < SemTab.size(); ++i) {
				stringstream ss;
				ss << right << setw(3) << i << "  "
					<< left << setw(24) << SemTab[i].name
					<< right << setw(8) << SemTab[i].value << "  "
					<< left << setw(5) << (SemTab[i].initialized ? "да" : "не") << "  "
					<< right << setw(6) << SemTab[i].wait_q.size() << "  ";
				addRowWithUsers(ss.str(), getUsers(EK_SEM, static_cast<int32_t>(i)));
			}
		}

		Console::OvAdd("");

		// 3. Вектори за превод (xlat) на активните процеси
		Console::OvAdd("Вектори за превод (xlat) на активните процеси:");
		bool any_xlat = false;
		for (int i = 1; i <= MAX_PROCS; ++i) {
			if (Procs[i].used && Procs[i].state != PS_DONE && !Procs[i].xlat.empty()) {
				any_xlat = true;
				Console::OvAdd("  [" + to_string(Procs[i].pid) + "] " + Procs[i].module_name + ":");
				for (size_t k = 0; k < Procs[i].xlat.size(); ++k) {
					const auto& x = Procs[i].xlat[k];
					string kind_str = (x.kind == EK_SHARED) ? "SHARED" : "SEM";
					string name_str = (x.kind == EK_SHARED) ? SharedTab[x.idx].name : SemTab[x.idx].name;
					Console::OvAdd("      xlat[" + to_string(k) + "] -> " + kind_str + "[" + to_string(x.idx) + "] (" + name_str + ")");
				}
			}
		}
		if (!any_xlat) {
			Console::OvAdd("  (няма активни процеси с външни имена)");
		}

		Console::OvShow();
	}

	else if (cmd == "input") {
		int32_t val;
		if (!(iss >> val)) {
			Console::SysMsg("Употреба: input <цяло число>");
			return;
		}

		// Прескачане на евентуални невалидни записи в началото на опашката
		while (!InputQueue.empty()) {
			int s = InputQueue.front();
			if (s >= 1 && s <= MAX_PROCS && Procs[s].used && Procs[s].state == PS_BLOCKED_IN) {
				break;
			}
			InputQueue.erase(InputQueue.begin());
		}

		if (InputQueue.empty()) {
			Console::SysMsg("Няма процес, чакащ за вход.");
			return;
		}

		int slot = InputQueue.front();
		InputQueue.erase(InputQueue.begin());

		Procs[slot].acc = val;
		Procs[slot].state = PS_READY;

		Console::UserLine("[" + to_string(Procs[slot].pid) + "] вход: " + to_string(val));
		Console::SysMsg("[" + to_string(Procs[slot].pid) + "] получи вход " + to_string(val) + " (готов)");

		if (trace_on && (trace_pid == 0 || trace_pid == Procs[slot].pid)) {
			Console::UserLine("      -> Прочетена стойност: " + to_string(val));
		}
		NotifyNextInputWaiter();
	}

	else if (cmd == "sem") {
		Console::OvClear();
		Console::OvAdd("Семафори (брояч, държащи процеси и опашка на блокираните)");
		Console::OvAdd("");

		if (SemTab.empty()) {
			Console::OvAdd("  (няма регистрирани семафори)");
		}
		else {
			Console::OvAdd("  #  Име                 Стойност  Държи                  Опашка (FIFO)");
			Console::OvAdd(" ---------------------------------------------------------------------------");
			for (size_t i = 0; i < SemTab.size(); ++i) {
				string hstr;
				for (int32_t hpid : SemTab[i].holders) {
					if (!hstr.empty()) hstr += ", ";
					int hs = FindSlotByPid(hpid);
					if (hs != 0 && Procs[hs].state != PS_DONE) {
						hstr += "[" + to_string(hpid) + "]";
					}
					else {
						hstr += "[" + to_string(hpid) + "](НЕАКТ.)";
					}
				}
				if (hstr.empty()) hstr = "-";

				vector<string> q_items;
				for (int slot : SemTab[i].wait_q) {
					if (slot >= 1 && slot <= MAX_PROCS && Procs[slot].used) {
						q_items.push_back("[" + to_string(Procs[slot].pid) + "] " + Procs[slot].module_name);
					}
				}

				stringstream ss;
				ss << right << setw(3) << i << "  "
					<< left << setw(18) << SemTab[i].name << "  "
					<< right << setw(8) << SemTab[i].value << "  "
					<< left << setw(21) << hstr << "  ";
				string prefix = ss.str();

				if (q_items.empty()) {
					Console::OvAdd(prefix + "(празна)");
				}
				else {
					Console::OvAdd(prefix + q_items[0]);
					string pad(prefix.size(), ' ');
					for (size_t k = 1; k < q_items.size(); ++k) {
						Console::OvAdd(pad + q_items[k]);
					}
				}
			}
		}

		Console::OvShow();
	}

	else if (cmd == "blocked") {
		Console::OvClear();
		Console::OvAdd("Блокирани процеси и входна опашка");
		Console::OvAdd("");

		// 1. Входна опашка (PS_BLOCKED_IN)
		Console::OvAdd("Чакащи за вход (FIFO опашка):");
		if (InputQueue.empty()) {
			Console::OvAdd("  (няма процеси, чакащи за вход)");
		}
		else {
			Console::OvAdd("  #   PID  Модул");
			Console::OvAdd(" --------------------------------------------");
			int pos = 1;
			for (int slot : InputQueue) {
				if (slot >= 1 && slot <= MAX_PROCS && Procs[slot].used && Procs[slot].state == PS_BLOCKED_IN) {
					stringstream ss;
					ss << right << setw(3) << pos++ << "  "
						<< right << setw(4) << Procs[slot].pid << "  "
						<< Procs[slot].module_name;
					Console::OvAdd(ss.str());
				}
			}
		}

		Console::OvAdd("");

		// 2. Блокирани от семафори (PS_BLOCKED_SEM)
		Console::OvAdd("Блокирани от семафор:");
		bool any_sem = false;
		for (int i = 1; i <= MAX_PROCS; ++i) {
			if (Procs[i].used && Procs[i].state == PS_BLOCKED_SEM) {
				if (!any_sem) {
					Console::OvAdd("  PID  Модул                     Семафор");
					Console::OvAdd(" ---------------------------------------------------------");
					any_sem = true;
				}
				string sname = (Procs[i].blocked_sem >= 0 && Procs[i].blocked_sem < static_cast<int32_t>(SemTab.size()))
					? SemTab[Procs[i].blocked_sem].name
					: "?";
				stringstream ss;
				ss << right << setw(5) << Procs[i].pid << "  "
					<< left << setw(24) << Procs[i].module_name << "  "
					<< sname;
				Console::OvAdd(ss.str());
			}
		}
		if (!any_sem) {
			Console::OvAdd("  (няма процеси, блокирани от семафор)");
		}

		Console::OvAdd("");

		// 3. Чакащи за памет (PS_WAIT_MEM)
		Console::OvAdd("Чакащи за памет:");
		bool any_mem = false;
		for (int i = 1; i <= MAX_PROCS; ++i) {
			if (Procs[i].used && Procs[i].state == PS_WAIT_MEM) {
				if (!any_mem) {
					Console::OvAdd("  PID  Модул                     Размер");
					Console::OvAdd(" ---------------------------------------------------------");
					any_mem = true;
				}
				stringstream ss;
				ss << right << setw(5) << Procs[i].pid << "  "
					<< left << setw(24) << Procs[i].module_name << "  "
					<< Procs[i].image_size << " думи";
				Console::OvAdd(ss.str());
			}
		}
		if (!any_mem) {
			Console::OvAdd("  (няма процеси, чакащи за памет)");
		}

		Console::OvShow();
	}

	else if (cmd == "compiler") {
		string rest;
		getline(iss, rest);

		// Премахване на водещи и крайни интервали
		size_t first = rest.find_first_not_of(" \t");
		if (first == string::npos) {
			Console::SysMsg("Текущ компилатор: " + compiler_path);
			return;
		}
		size_t last = rest.find_last_not_of(" \t");
		string new_path = rest.substr(first, last - first + 1);

		// Премахване на евентуални външни кавички
		if (new_path.size() >= 2 && new_path.front() == '"' && new_path.back() == '"') {
			new_path = new_path.substr(1, new_path.size() - 2);
		}

		compiler_path = new_path;
		DWORD attr = GetFileAttributesA(compiler_path.c_str());
		if (attr == INVALID_FILE_ATTRIBUTES) {
			Console::SysMsg("Компилатор: " + compiler_path + " (внимание: файлът не е намерен на този път)");
		}
		else {
			Console::SysMsg("Пътят до компилатора е зададен: " + compiler_path);
		}
	}

	else if (cmd == "compile") {
		string src, out_mod;
		if (!ReadArg(iss, src)) {
			Console::SysMsg("Употреба: compile <source.txt> [module.vmx]");
			return;
		}
		bool has_out = ReadArg(iss, out_mod);

		// Ако липсва разширение и файлът не съществува, добавяме .txt
		if (GetFileAttributesA(src.c_str()) == INVALID_FILE_ATTRIBUTES) {
			size_t slash = src.find_last_of("/\\");
			size_t dot = src.find_last_of('.');
			if (dot == string::npos || (slash != string::npos && dot < slash)) {
				src += ".txt";
			}
		}

		if (GetFileAttributesA(src.c_str()) == INVALID_FILE_ATTRIBUTES) {
			Console::SysMsg("Грешка: Изходният файл '" + src + "' не е намерен.");
			return;
		}

		if (has_out && out_mod.find(".vmx") == string::npos) {
			out_mod += ".vmx";
		}

		// Изграждане на командния ред: "LinklangCompiler.exe" "<source.txt>" ["<module.vmx>"]
		string cmd_line = "\"" + compiler_path + "\" \"" + src + "\"";
		if (has_out) {
			cmd_line += " \"" + out_mod + "\"";
		}

		Console::SysMsg("Компилиране: " + src + (has_out ? (" -> " + out_mod) : "") + " ...");

		string comp_out;
		DWORD exit_code = 0;
		string stdin_data = src + "\nexit\n";
		if (!RunExternalCompiler(cmd_line, stdin_data, comp_out, exit_code)) {
			Console::SysMsg("Грешка: Не може да се стартира '" + compiler_path + "'. Проверете с: compiler <path>");
			return;
		}

		// Филтриране на интерактивната подкана и повторния банер при exit
		string clean_out = UTF8ToCP1251IfNeeded(comp_out);
		const string prompt_str = "Enter <source.txt> (empty or exit to quit):";
		const string banner_str = "Linklang Compiler";

		vector<string> lines;
		istringstream oss(clean_out);
		string ln;
		int banner_count = 0;
		int prompt_count = 0;

		while (getline(oss, ln)) {
			if (!ln.empty() && ln.back() == '\r') ln.pop_back();

			// При второто завъртане на цикъла (преди exit) спираме да добавяме редове
			if (ln == banner_str) {
				banner_count++;
				if (banner_count >= 2) break;
			}

			size_t pos = ln.find(prompt_str);
			if (pos != string::npos) {
				prompt_count++;
				if (prompt_count >= 2) break;

				// Изтриваме самата подкана и интервалите след нея, но запазваме остатъка от реда
				ln.erase(pos, prompt_str.size());
				while (pos < ln.size() && ln[pos] == ' ') {
					ln.erase(pos, 1);
				}
				if (ln.empty()) continue;
			}

			lines.push_back(ln);
		}

		// Премахваме евентуалните празни редове в края
		while (!lines.empty() && lines.back().find_first_not_of(" \t") == string::npos) {
			lines.pop_back();
		}

		if (!lines.empty()) {
			Console::OvClear();
			for (const string& out_ln : lines) {
				Console::OvAdd(out_ln);
			}
			Console::OvShow();
		}
	}

	else if (cmd == "help") {
		Console::OvClear();
		Console::OvAdd("Системни команди на конзолата");
		Console::OvAdd("");

		// Помощна ламбда функция за подравняване на командите и описанията
		auto addHelp = [](const string& command, const string& desc) {
			stringstream ss;
			ss << left << setw(35) << command << desc;
			Console::OvAdd(ss.str());
			};

		addHelp("run <module> [prio=n] [time=n]", "стартиране на нов процес");
		addHelp("compile <source.txt> [module.vmx]", "извикване на външния компилатор");
		addHelp("compiler [path]", "показване или задаване на пътя до компилатора");
		addHelp("kill <pid>", "прекратяване на процес");
		addHelp("killall [module]", "прекратяване на всички процеси или по модул");
		addHelp("proc", "таблица на всички процеси (PCB)");
		addHelp("ready", "таблица на готовите процеси");
		addHelp("blocked", "блокирани процеси и входна опашка");
		addHelp("sem", "семафори: стойност и опашка на блокираните");
		addHelp("sysmem", "системни таблици (общи променливи, семафори, xlat)");
		addHelp("mem", "карта на потребителската памет и фрагментация");
		addHelp("policy fifo|sjf|rr", "стратегия за диспечиране");
		addHelp("quantum <n>", "квант време в брой инструкции (за rr)");
		addHelp("memfit first|best|worst", "стратегия за разпределяне на паметта");
		addHelp("pause", "замразяване на всички процеси");
		addHelp("resume", "възобновяване на изпълнението");
		addHelp("trace on|off|<pid>", "трасиране на инструкциите");
		addHelp("input <n>", "подаване на стойност за чакащ по вход процес");
		addHelp("help", "този списък");
		addHelp("quit", "изход");

		Console::OvShow();
	}

	else {
		// При въвеждане на грешна команда, насочваме потребителя към help
		Console::SysMsg("Непозната команда. Въведете help за списък с команди.");
	}
}

bool deadlock_reported = false;

// Детекция на взаимна блокировка (deadlock)
void CheckDeadlock() {
	if (Console::paused || cur_slot != 0 || CPU::HasReady()) {
		deadlock_reported = false;
		return;
	}

	bool any_in = false, any_sem = false, any_mem = false;
	for (int i = 1; i <= MAX_PROCS; ++i) {
		if (!Procs[i].used || Procs[i].state == PS_DONE) continue;
		if (Procs[i].state == PS_BLOCKED_IN) any_in = true;
		else if (Procs[i].state == PS_BLOCKED_SEM) any_sem = true;
		else if (Procs[i].state == PS_WAIT_MEM) any_mem = true;
	}

	// Няма готови и няма чакащи вход от потребителя, но има процеси в блокирано състояние
	if (!any_in && (any_sem || any_mem)) {
		if (!deadlock_reported) {
			deadlock_reported = true;
			//Console::SysMsg("ВНИМАНИЕ: Всички активни процеси са блокирани (deadlock). Проверете с 'blocked'/'sem'/'mem'.");
		}
	}
	else {
		deadlock_reported = false;
	}
}

int main(int argc, char* argv[]) {
	system("chcp 1251 > nul");

	// Инициализация на празни слотове
	for (int i = 1; i <= MAX_PROCS; ++i) {
		Procs[i].used = false;
	}

	Console::Init();
	Console::UserLine("Виртуална машина VM(Linklang) – потребителска конзола");
	Console::UserLine("Изходът на процесите се появява тук, маркиран с техния идентификатор.");
	Console::UserLine("");
	Console::SysMsg("Системата е готова. Въведете 'help' за списъка с команди.");

	// Инициализация на паметите (потребителска и системна)
	MemInit();
	SysMemInit();

	// Основен цикъл на ОС
	while (is_running) {
		// 1. Споделяне на времето с процесора (само ако системата не е на пауза)
		if (!Console::paused) {
			CPU::RunSlice();
		}

		// 2. Неблокирано четене от клавиатурата за системната конзола
		char c;
		while (Console::ReadCharNB(c)) {
			if (c == '\r' || c == '\n') {
				if (!Console::line_buf.empty()) {
					Console::SysMsg("> " + Console::line_buf);
					ProcessCommand(Console::line_buf);
					Console::line_buf = "";
				}
				Console::DrawPrompt();
			}
			else if (c == '\b' || c == 127) {
				if (!Console::line_buf.empty()) Console::line_buf.pop_back();
				Console::DrawPrompt();
			}
			else if (c == 27) { // ESC изчиства реда
				Console::line_buf = "";
				Console::DrawPrompt();
			}
			else if (static_cast<unsigned char>(c) >= 32) {
				Console::line_buf += c;
				Console::DrawPrompt();
			}
		}

		// 3. Ако системата е на пауза или бездейства, приспиваме леко за пестене на CPU ресурс
		if (Console::paused || (cur_slot == 0 && !CPU::HasReady())) {
			CheckDeadlock();
			Sleep(5);
		}
	}

	Console::Done();
	return 0;
}