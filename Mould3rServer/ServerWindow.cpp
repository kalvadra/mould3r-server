// ServerWindow.cpp — see ServerWindow.h.
#include "ServerWindow.h"   // wx first

#include <wx/clipbrd.h>
#include <wx/fileconf.h>
#include <wx/ffile.h>
#include <wx/checkbox.h>
#include <wx/dcbuffer.h>
#include <wx/display.h>
#include <wx/filename.h>
#include <wx/gauge.h>
#include <wx/graphics.h>
#include <wx/listctrl.h>
#include <wx/stdpaths.h>
#include <wx/taskbar.h>
#include <wx/utils.h>

#ifdef __WXMSW__
#include <wx/msw/wrapwin.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <thread>

#include "Fill3DJob.h"
#include "MeshWorker.h"
#include "Discovery.h"
#include "RemoteJobRunner.h"
#include "RoundedButton.h"
#include "SampleJob.h"
#include "Version.h"
#include "style.h"

namespace fs = std::filesystem;
using M3Net::Stage;

namespace
{
    const wxString kTitle = "Mould3r Compute Server";
    const wxColour kGreen(0x3C, 0xC8, 0x4E), kGrey(0x7A, 0x84, 0x96), kRed(0xD0, 0x46, 0x46);

    wxString U(const std::string& s) { return wxString::FromUTF8(s.c_str()); }

    uint64_t PhysicalMemory()
    {
#ifdef __WXMSW__
        MEMORYSTATUSEX m = {};
        m.dwLength = sizeof(m);
        return ::GlobalMemoryStatusEx(&m) ? (uint64_t)m.ullTotalPhys : 0;
#else
        return (uint64_t)sysconf(_SC_PHYS_PAGES) * (uint64_t)sysconf(_SC_PAGE_SIZE);
#endif
    }

    // A PC that falls asleep half way through a job is no use as a server.
    void KeepAwake(bool busy)
    {
#ifdef __WXMSW__
        static bool now = false;
        if (busy == now) return;
        now = busy;
        ::SetThreadExecutionState(busy ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED : ES_CONTINUOUS);
#else
        (void)busy;
#endif
    }

    wxString Duration(double s)
    {
        if (s < 60.0) return wxString::Format("%.0f s", s);
        const long t = std::lround(s);
        return t < 3600 ? wxString::Format("%ld min %02ld s", t / 60, t % 60)
                        : wxString::Format("%ld h %02ld min", t / 3600, t / 60 % 60);
    }
    wxString Bytes(uint64_t b)
    {
        return b < 1000000 ? wxString::Format("%.0f KB", std::max(1.0, (double)b / 1e3)) : wxString::Format("%.1f MB", (double)b / 1e6);
    }
    wxString Kind(SimJob::Type t) { return t == SimJob::Type::MeshTet ? "3D mesh" : "3D fill"; }
    wxString State(const M3Net::JobStatus& s)
    {
        switch (s.stage)
        {
        case Stage::AwaitingInput: return "Receiving";
        case Stage::Queued:        return "Waiting";
        case Stage::Running:       return "Running";
        case Stage::Finished:      return "Finished";
        case Stage::Cancelled:     return "Cancelled";
        case Stage::Failed:        break;
        }
        return "Failed";
    }

    wxStaticText* Label(wxWindow* parent, const wxString& text, const wxColour& colour, int points = 9, bool bold = false)
    {
        auto* t = new wxStaticText(parent, wxID_ANY, text);
        t->SetForegroundColour(colour);
        wxFont f = t->GetFont();
        f.SetPointSize(Style::Ui(points));
        if (bold) f.SetWeight(wxFONTWEIGHT_BOLD);
        t->SetFont(f);
        return t;
    }
    RoundedButton* Button(wxWindow* parent, const wxString& text, const wxColour& colour, int width)
    {
        auto* b = new RoundedButton(parent, wxID_ANY, text, wxDefaultPosition, parent->FromDIP(wxSize(width, 30)));
        b->SetMinSize(parent->FromDIP(wxSize(width, 30)));
        b->SetBackgroundColour(colour);
        b->SetForegroundColour(Style::TextPrimary);
        return b;
    }
    // RoundedButton paints itself, so on Windows it must be told to when this changes.
    void SetEnabled(RoundedButton* b, bool on)
    {
        if (b->IsEnabled() == on) return;
        b->Enable(on);
        b->Refresh();
    }
    wxTextCtrl* Box(wxWindow* parent, const wxString& text, int width, long style = 0)
    {
        auto* b = new wxTextCtrl(parent, wxID_ANY, text, wxDefaultPosition, parent->FromDIP(wxSize(width, -1)), style | wxBORDER_SIMPLE);
        b->SetBackgroundColour(Style::InputBg);
        b->SetForegroundColour(Style::TextPrimary);
        return b;
    }
}

// ---- The icon near the clock -------------------------------------------------------
class ServerTrayIcon : public wxTaskBarIcon
{
public:
    explicit ServerTrayIcon(ServerWindow* w) : m_w(w)
    {
        Bind(wxEVT_TASKBAR_LEFT_DCLICK, [this](wxTaskBarIconEvent&) { m_w->Reveal(); });
        Bind(wxEVT_MENU, [this](wxCommandEvent&) { m_w->Reveal(); }, ID_OPEN);
        Bind(wxEVT_MENU, [this](wxCommandEvent&) { m_w->ToggleServer(); }, ID_TOGGLE);
        // After the menu is gone: quitting destroys this icon.
        Bind(wxEVT_MENU, [this](wxCommandEvent&) { m_w->CallAfter([w = m_w] { w->Quit(); }); }, ID_QUIT);
    }
    wxMenu* CreatePopupMenu() override
    {
        auto* m = new wxMenu;
        m->Append(ID_OPEN, "Open");
        m->Append(ID_TOGGLE, m_w->ServerRunning() ? "Stop server" : "Start server");
        m->AppendSeparator();
        m->Append(ID_QUIT, "Quit");
        return m;
    }

private:
    enum { ID_OPEN = wxID_HIGHEST + 1, ID_TOGGLE, ID_QUIT };
    ServerWindow* m_w;
};

// ---- Window ------------------------------------------------------------------------
ServerWindow::ServerWindow()
    : wxFrame(nullptr, wxID_ANY, kTitle, wxDefaultPosition, wxDefaultSize), m_timer(this)
{
    m_dataFolder = wxStandardPaths::Get().GetUserLocalDataDir();
    LoadSettings();
    const uint64_t ram = PhysicalMemory();
    m_memoryLimit = ram / 10 * 9;
    m_runner = std::make_unique<LocalJobRunner>(fs::path(wxStandardPaths::Get().GetExecutablePath().ToStdWstring()), m_memoryLimit);

    BuildUi();
#ifdef __WXMSW__
    m_icon = wxIcon("IDI_ICON1", wxBITMAP_TYPE_ICO_RESOURCE, 16, 16);
    wxIconBundle icons;
    for (int size : { 16, 32, 48, 256 }) icons.AddIcon(wxIcon("IDI_ICON1", wxBITMAP_TYPE_ICO_RESOURCE, size, size));
    SetIcons(icons);
#endif
    if (wxTaskBarIcon::IsAvailable())
    {
        m_tray = new ServerTrayIcon(this);
        if (m_icon.IsOk()) m_tray->SetIcon(m_icon, kTitle);
    }

    Bind(wxEVT_CLOSE_WINDOW, &ServerWindow::OnClose, this);
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { FollowTestJob(); RefreshState(); });
    m_timer.Start(250);

    Log(kTitle + " " + M3S_VERSION_STRING);
    Log(HasMesher() ? "3D mesher: included" : "3D mesher: not included in this build, so only fill jobs are accepted "
                                              "(run core\\third_party\\m3tetmesh\\build_windows.bat, then rebuild)");
#ifdef __WXMSW__
    if (m_memoryLimit) Log("Each job may use up to " + wxString::Format("%.0f GB", (double)m_memoryLimit / 1e9) + " of memory");
#endif
    {
        const fs::path data(m_dataFolder.ToStdWstring());
        std::string note, error;
        m_identity = Identity::Load(data / "identity.dat", note, error);
        for (const std::string& s : { note, error }) if (!s.empty()) Log(U(s));
        m_peers = std::make_shared<PeerList>(data / "paired.json");
        error.clear();
        if (!m_peers->Load(error)) Log(U(error));
    }
    StartServer();
    RefreshState();
}

ServerWindow::~ServerWindow()
{
    m_timer.Stop();
    m_testJob.reset();
    m_server.reset();     // stops, and with it the last calls to our log
    delete m_tray;
    KeepAwake(false);
}

wxPanel* ServerWindow::Card(wxWindow* parent, wxSizer* into, const wxString& title, wxSizer*& body, int proportion)
{
    auto* card = new wxPanel(parent);
    card->SetBackgroundColour(Style::CardBg);
    auto* all = new wxBoxSizer(wxVERTICAL);
    all->Add(Label(card, title, Style::TextSubtle, 10, true), 0, wxLEFT | wxRIGHT | wxTOP, FromDIP(14));
    body = new wxBoxSizer(wxVERTICAL);
    all->Add(body, 1, wxEXPAND | wxALL, FromDIP(14));
    card->SetSizer(all);
    into->Add(card, proportion, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
    return card;
}

void ServerWindow::BuildUi()
{
    const int gap = FromDIP(8);
    // Scrolls when the window is lower than everything in it.
    auto* root = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL | wxTAB_TRAVERSAL);
    root->SetScrollRate(0, FromDIP(10));
    root->SetBackgroundColour(Style::AppBg);
    auto* page = new wxBoxSizer(wxVERTICAL);

    // ---- State, and the one big button
    auto* head = new wxBoxSizer(wxHORIZONTAL);
    m_dot = new wxPanel(root, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(16, 16)));
    m_dot->SetMinSize(FromDIP(wxSize(16, 16)));
    m_dot->SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_dot->Bind(wxEVT_PAINT, [this](wxPaintEvent&)
    {
        wxAutoBufferedPaintDC dc(m_dot);
        dc.SetBackground(wxBrush(Style::AppBg));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc) return;
        gc->SetPen(*wxTRANSPARENT_PEN);
        gc->SetBrush(wxBrush(m_dot->GetForegroundColour()));
        const wxSize s = m_dot->GetClientSize();
        gc->DrawEllipse(1, 1, s.x - 2, s.y - 2);
    });
    m_state = Label(root, "Stopped", Style::TextPrimary, 15, true);
    m_startStop = Button(root, "Start server", Style::BtnGenerate, 130);
    m_startStop->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { ToggleServer(); });
    head->Add(m_dot, 0, wxALIGN_CENTRE_VERTICAL | wxRIGHT, gap);
    head->Add(m_state, 1, wxALIGN_CENTRE_VERTICAL);
    head->Add(m_startStop, 0, wxALIGN_CENTRE_VERTICAL);
    page->Add(head, 0, wxEXPAND | wxALL, FromDIP(14));

    // ---- This server
    wxSizer* body = nullptr;
    wxPanel* card = Card(root, page, "This server", body);
    auto* grid = new wxFlexGridSizer(2, FromDIP(8), FromDIP(12));
    grid->AddGrowableCol(1);
    auto row = [&](const wxString& name) { grid->Add(Label(card, name, Style::TextMuted), 0, wxALIGN_CENTRE_VERTICAL); };
    row("Name");
    auto* names = new wxBoxSizer(wxHORIZONTAL);
    m_nameBox = Box(card, m_name, 220);
    m_nameBox->SetMaxLength(60);
    m_portBox = Box(card, wxString::Format("%d", m_port), 64);
    m_portBox->SetMaxLength(5);
    names->Add(m_nameBox, 0, wxALIGN_CENTRE_VERTICAL);
    names->Add(Label(card, "Port", Style::TextMuted), 0, wxALIGN_CENTRE_VERTICAL | wxLEFT, FromDIP(18));
    names->Add(m_portBox, 0, wxALIGN_CENTRE_VERTICAL | wxLEFT, gap);
    names->Add(Label(card, "Stop the server to change these", Style::TextMuted, 8), 0, wxALIGN_CENTRE_VERTICAL | wxLEFT, FromDIP(12));
    grid->Add(names, 1, wxEXPAND);
    row("Address");
    auto* address = new wxBoxSizer(wxHORIZONTAL);
    m_address = Label(card, "-", Style::TextPrimary, 11, true);
    m_copyAddress = Button(card, "Copy", Style::BtnSmall, 64);
    m_copyAddress->Bind(wxEVT_BUTTON, [this](wxCommandEvent&)
    {
        if (!wxTheClipboard->Open()) return;
        wxTheClipboard->SetData(new wxTextDataObject(m_firstAddress));
        wxTheClipboard->Close();
    });
    address->Add(m_address, 0, wxALIGN_CENTRE_VERTICAL | wxRIGHT, FromDIP(12));
    address->Add(m_copyAddress, 0, wxALIGN_CENTRE_VERTICAL);
    grid->Add(address, 1, wxEXPAND);
    row("Who can connect");
    auto* who = new wxBoxSizer(wxHORIZONTAL);
    who->Add(Label(card, "Paired apps on this PC, plus:", Style::TextPrimary), 0, wxALIGN_CENTRE_VERTICAL | wxRIGHT, gap);
    m_networkBox = new wxCheckBox(card, wxID_ANY, "Other PCs on this network");
    m_networkBox->SetForegroundColour(Style::TextPrimary);
    m_networkBox->SetValue(m_network);
    m_networkBox->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent& e) { UseNetwork(e.IsChecked()); });
    who->Add(m_networkBox, 0, wxALIGN_CENTRE_VERTICAL);
    grid->Add(who, 0, wxALIGN_CENTRE_VERTICAL);
    body->Add(grid, 0, wxEXPAND);

    // ---- Pairing
    card = Card(root, page, "Paired apps", body);
    auto* pairing = new wxBoxSizer(wxHORIZONTAL);
    m_code = Label(card, "", Style::TextPrimary, 18, true);
    m_code->SetFont(wxFont(wxFontInfo(Style::Ui(18)).Family(wxFONTFAMILY_TELETYPE).Bold()));
    m_copyCode = Button(card, "Copy", Style::BtnSmall, 64);
    m_copyCode->Bind(wxEVT_BUTTON, [this](wxCommandEvent&)
    {
        if (!wxTheClipboard->Open()) return;
        wxTheClipboard->SetData(new wxTextDataObject(m_code->GetLabel()));
        wxTheClipboard->Close();
    });
    m_pairHint = Label(card, "", Style::TextMuted);
    m_pair = Button(card, "Pair an app", Style::BtnSecondarySelected, 108);
    m_pair->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { TogglePairing(); });
    pairing->Add(m_code, 0, wxALIGN_CENTRE_VERTICAL | wxRIGHT, FromDIP(12));
    pairing->Add(m_copyCode, 0, wxALIGN_CENTRE_VERTICAL | wxRIGHT, FromDIP(12));
    pairing->Add(m_pairHint, 1, wxALIGN_CENTRE_VERTICAL);
    pairing->Add(m_pair, 0, wxALIGN_CENTRE_VERTICAL | wxLEFT, gap);
    pairing->SetMinSize(FromDIP(wxSize(-1, 34)));
    body->Add(pairing, 0, wxEXPAND | wxBOTTOM, gap);
    auto* known = new wxBoxSizer(wxHORIZONTAL);
    m_paired = new wxListCtrl(card, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, 64)), wxLC_REPORT | wxLC_SINGLE_SEL | wxBORDER_SIMPLE);
    m_paired->SetBackgroundColour(Style::InputBg);
    m_paired->SetTextColour(Style::TextPrimary);
    m_paired->InsertColumn(0, "Name", wxLIST_FORMAT_LEFT, FromDIP(260));
    m_paired->InsertColumn(1, "Paired on", wxLIST_FORMAT_LEFT, FromDIP(150));
    m_paired->InsertColumn(2, "Identity", wxLIST_FORMAT_LEFT, FromDIP(120));
    m_remove = Button(card, "Remove", Style::BtnSmall, 108);
    m_remove->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { RemovePaired(); });
    known->Add(m_paired, 1, wxEXPAND);
    known->Add(m_remove, 0, wxLEFT, gap);
    body->Add(known, 0, wxEXPAND);

    // ---- Jobs
    card = Card(root, page, "Jobs", body, 1);
    auto* now = new wxBoxSizer(wxHORIZONTAL);
    m_current = Label(card, "Nothing running", Style::TextPrimary);
    m_gauge = new wxGauge(card, wxID_ANY, 1000, wxDefaultPosition, FromDIP(wxSize(160, 10)), wxGA_HORIZONTAL | wxGA_SMOOTH);
    m_cancel = Button(card, "Cancel job", Style::BtnSmall, 92);
    m_cancel->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { if (m_server && !m_currentId.empty()) m_server->Cancel(m_currentId); });
    now->Add(m_current, 1, wxALIGN_CENTRE_VERTICAL);
    now->Add(m_gauge, 0, wxALIGN_CENTRE_VERTICAL | wxLEFT | wxRIGHT, FromDIP(12));
    now->Add(m_cancel, 0, wxALIGN_CENTRE_VERTICAL);
    body->Add(now, 0, wxEXPAND | wxBOTTOM, gap);
    m_list = new wxListCtrl(card, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, 84)), wxLC_REPORT | wxLC_SINGLE_SEL | wxBORDER_SIMPLE);
    m_list->SetBackgroundColour(Style::InputBg);
    m_list->SetTextColour(Style::TextPrimary);
    const struct { const char* title; int width; } cols[] = { { "Job", 64 }, { "Type", 66 }, { "From", 110 }, { "State", 76 }, { "Received", 74 }, { "Took", 84 }, { "Sent", 66 }, { "Result", 66 }, { "Note", 120 } };
    for (int i = 0; i < 9; ++i) m_list->InsertColumn(i, cols[i].title, wxLIST_FORMAT_LEFT, FromDIP(cols[i].width));
    // The last column takes what is left.
    m_list->Bind(wxEVT_SIZE, [this](wxSizeEvent& e)
    {
        e.Skip();
        int used = wxSystemSettings::GetMetric(wxSYS_VSCROLL_X, m_list) + FromDIP(4);
        for (int i = 0; i < 8; ++i) used += m_list->GetColumnWidth(i);
        m_list->SetColumnWidth(8, std::max(FromDIP(120), m_list->GetSize().x - used));
    });
    body->Add(m_list, 1, wxEXPAND);

    // ---- Log
    card = Card(root, page, "Log", body, 1);
    m_log = Box(card, "", -1, wxTE_MULTILINE | wxTE_READONLY | wxTE_DONTWRAP);
    m_log->SetFont(wxFont(wxFontInfo(Style::Ui(9)).Family(wxFONTFAMILY_TELETYPE)));
    m_log->SetMinSize(FromDIP(wxSize(-1, 60)));
    body->Add(m_log, 1, wxEXPAND | wxBOTTOM, gap);
    auto* tools = new wxBoxSizer(wxHORIZONTAL);
    m_test = Button(card, "Run a test job", Style::BtnSecondarySelected, 120);
    m_test->SetToolTip("Sends a small sample fill to this server, as Mould3r would, and checks the answer");
    m_test->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { StartTestJob(); });
    auto* copy = Button(card, "Copy debug info", Style::BtnSmall, 124);
    copy->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { CopyDebugInfo(); });
    auto* folder = Button(card, "Open data folder", Style::BtnSmall, 124);
    folder->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { wxLaunchDefaultApplication(m_dataFolder); });
    tools->Add(m_test, 0, wxRIGHT, gap);
    tools->Add(copy, 0, wxRIGHT, gap);
    tools->Add(folder, 0);
    body->Add(tools, 0);

    root->SetSizer(page);
    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(root, 1, wxEXPAND);
    SetSizer(outer);
    // As tall as the screen has room for, on a small or strongly scaled one.
    const wxSize room = wxDisplay(this).GetClientArea().GetSize() - FromDIP(wxSize(40, 60));
    auto fitted = [&](int w, int h) { wxSize s = FromDIP(wxSize(w, h)); s.DecTo(room); return s; };
    SetClientSize(fitted(820, 800));
    SetMinClientSize(fitted(720, 420));
    Centre();
}

// ---- Start / stop ----------------------------------------------------------------------
void ServerWindow::StartServer()
{
    if (ServerRunning() || !m_identity) return;
    long port = 0;
    const wxString name = m_nameBox->GetValue().Strip(wxString::both);
    if (!m_portBox->GetValue().ToLong(&port) || port < 1024 || port > 65535)
    {
        Log("The port must be a number from 1024 to 65535");
        return;
    }
    m_name = name.empty() ? wxGetHostName() : name;
    m_port = (int)port;
    m_nameBox->ChangeValue(m_name);
    SaveSettings();

    JobServer::Options o;
    o.name = std::string(m_name.utf8_str());
    o.version = M3S_VERSION_STRING;
    o.port = m_port;
    o.network = m_network;
    o.identity = m_identity;
    o.peers = m_peers;
    o.folder = fs::path(m_dataFolder.ToStdWstring()) / "jobs";
    if (!HasMesher()) o.types = { SimJob::Type::Fill3D };
    m_server = std::make_unique<JobServer>(*m_runner, o);
    m_server->SetLog([this](const std::string& s) { std::lock_guard<std::mutex> l(m_logMutex); m_logQueue.push_back(U(s)); });
    std::string error;
    if (!m_server->Start(error))
    {
        m_server.reset();
        Log(U(error));
    }
}

void ServerWindow::StopServer()
{
    if (!m_server) return;
    wxBusyCursor busy;
    m_testJob.reset();
    m_server->Stop();
}

void ServerWindow::ToggleServer()
{
    if (ServerRunning())
    {
        if (JobActive() && wxMessageBox("A job is running. Stop the server and cancel it?", kTitle, wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) != wxYES)
            return;
        StopServer();
    }
    else
        StartServer();
    RefreshState();
}

void ServerWindow::UseNetwork(bool on)
{
    if (JobActive() && wxMessageBox("A job is running. Restart the server and cancel it?", kTitle, wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) != wxYES)
    {
        m_networkBox->SetValue(m_network);
        return;
    }
    m_network = on;
    SaveSettings();
    if (ServerRunning())
    {
        StopServer();
        StartServer();
    }
    if (on) Log("If Windows asks, allow this program on private networks. Without that, other PCs can't reach it");
    m_addressAge = 0;
    RefreshState();
}

bool ServerWindow::JobActive() const
{
    if (!ServerRunning()) return false;
    for (const JobServer::JobView& j : m_server->Jobs()) if (!M3Net::Ended(j.status.stage)) return true;
    return false;
}

void ServerWindow::Quit()
{
    if (m_quitting) return;
    if (JobActive())
    {
        Reveal();
        if (wxMessageBox("A job is running. Quit and cancel it?", kTitle, wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) != wxYES) return;
    }
    m_quitting = true;
    Close(true);
}

void ServerWindow::OnClose(wxCloseEvent& e)
{
    // The X button hides the window; the server goes on. Quit, or Windows shutting down, really closes.
    if (!m_quitting && e.CanVeto() && m_tray && m_tray->IsIconInstalled())
    {
        e.Veto();
        Hide();
        if (!m_toldAboutTray)
        {
            m_toldAboutTray = true;
#ifdef __WXMSW__
            m_tray->ShowBalloon(kTitle, ServerRunning() ? "Still running. Right-click this icon to stop or quit."
                                                        : "Still here. Right-click this icon to start the server or quit.", 5000);
#endif
            SaveSettings();
        }
        return;
    }
    if (!m_quitting && e.CanVeto() && JobActive() &&
        wxMessageBox("A job is running. Quit and cancel it?", kTitle, wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) != wxYES)
    {
        e.Veto();
        return;
    }
    m_timer.Stop();
    StopServer();
    WriteQueuedLog();
    Destroy();
}

void ServerWindow::Reveal()
{
    Show();
    Iconize(false);
    Raise();
}

// ---- What changes by itself -------------------------------------------------------------
void ServerWindow::WriteQueuedLog()
{
    std::vector<wxString> lines;
    { std::lock_guard<std::mutex> l(m_logMutex); lines.swap(m_logQueue); }
    for (const wxString& s : lines) Log(s);
}

void ServerWindow::RefreshState()
{
    WriteQueuedLog();
    const bool on = ServerRunning();
    const wxString state = on ? "Running" : "Stopped";
    if (m_state->GetLabel() != state || !m_dot->GetForegroundColour().IsOk() || m_address->GetLabel() == "-")
    {
        m_state->SetLabel(state);
        m_dot->SetForegroundColour(on ? kGreen : kGrey);
        m_dot->Refresh();
        m_startStop->SetLabel(on ? "Stop server" : "Start server");
        m_startStop->SetBackgroundColour(on ? Style::BtnSecondary : Style::BtnGenerate);
        m_startStop->Refresh();
        m_addressAge = 0;
        SetEnabled(m_copyAddress, on);
        m_nameBox->SetEditable(!on);
        m_portBox->SetEditable(!on);
        m_nameBox->SetForegroundColour(on ? Style::TextMuted : Style::TextPrimary);
        m_portBox->SetForegroundColour(on ? Style::TextMuted : Style::TextPrimary);
        m_nameBox->Refresh();
        m_portBox->Refresh();
        if (m_tray && m_icon.IsOk()) m_tray->SetIcon(m_icon, kTitle + (on ? ": running" : ": stopped"));
    }
    RefreshAddress();
    SetEnabled(m_test, on && !m_testJob);
    RefreshPairing();
    RefreshJobs();
}

void ServerWindow::RefreshAddress()
{
    if (m_addressAge++ % 20) return;   // every 5 s: networks come and go
    wxString text = "Not running";
    m_firstAddress.clear();
    if (ServerRunning())
    {
        const wxString port = wxString::Format(":%d", m_server->Port());
        std::vector<wxString> at;
        if (m_network) for (const M3Net::Nic& n : M3Net::Nics()) at.push_back(U(n.address) + port);
        if (at.empty()) at.push_back("127.0.0.1" + port);
        m_firstAddress = text = at[0];
        for (size_t i = 1; i < at.size() && i < 3; ++i) text += "  or  " + at[i];
    }
    if (text == m_address->GetLabel()) return;
    m_address->SetLabel(text);
    m_address->GetParent()->Layout();
}

// ---- Pairing ------------------------------------------------------------------------
void ServerWindow::TogglePairing()
{
    if (!ServerRunning()) return;
    if (!m_code->GetLabel().empty())
    {
        m_server->ClosePairing();
        m_code->SetLabel("");
        m_pairHint->SetLabel("");
    }
    else
    {
        m_peersBefore = m_peers->All();
        m_code->SetLabel(U(m_server->OpenPairing()));
    }
    RefreshPairing();
}

void ServerWindow::RemovePaired()
{
    const long i = m_paired->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
    if (i < 0 || (size_t)i >= m_shownPeers.size()) return;
    const Peer p = m_shownPeers[(size_t)i];
    if (wxMessageBox("Remove " + U(p.name) + "? Its jobs are cancelled, and it has to pair again to use this server.", kTitle,
                     wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) != wxYES) return;
    std::string error;
    const bool ok = ServerRunning() ? m_server->Unpair(p.fingerprint, error) : m_peers->Remove(p.fingerprint, error);
    if (!ok) Log(U(error) + " " + U(p.name) + " is refused until the server is restarted.");
    if (m_code->GetLabel().empty()) m_pairHint->SetLabel("");
    RefreshPairing();
}

void ServerWindow::RefreshPairing()
{
    // ---- Who is paired
    const std::vector<Peer> peers = m_peers->All();
    auto same = [](const Peer& a, const Peer& b) { return a.fingerprint == b.fingerprint && a.name == b.name && a.pairedAt == b.pairedAt; };
    if (!std::equal(peers.begin(), peers.end(), m_shownPeers.begin(), m_shownPeers.end(), same))
    {
        m_shownPeers = peers;
        m_paired->DeleteAllItems();
        for (size_t i = 0; i < peers.size(); ++i)
        {
            m_paired->InsertItem((long)i, U(peers[i].name));
            m_paired->SetItem((long)i, 1, wxDateTime((time_t)peers[i].pairedAt).Format("%Y-%m-%d %H:%M"));
            m_paired->SetItem((long)i, 2, U(peers[i].fingerprint.substr(0, 12)));
        }
    }
    SetEnabled(m_remove, m_paired->GetSelectedItemCount() > 0);

    // ---- The open code
    const double left = ServerRunning() ? m_server->PairingSecondsLeft() : 0.0;
    wxString hint = m_pairHint->GetLabel();
    if (!m_code->GetLabel().empty() && left <= 0.0)
    {
        // Used, out of time, or tried wrongly too often.
        m_code->SetLabel("");
        hint = "The code is no longer valid. Get a new one to pair an app.";
        for (const Peer& p : peers)
            if (std::none_of(m_peersBefore.begin(), m_peersBefore.end(), [&](const Peer& b) { return same(b, p); })) hint = "Paired with " + U(p.name) + ".";
    }
    const bool open = !m_code->GetLabel().empty();
    if (open)
    {
        const int s = (int)std::ceil(left);
        hint = wxString::Format("Type it in Mould3r, once, within %d:%02d", s / 60, s % 60);
    }
    else if (hint.empty())
        hint = peers.empty() ? "No app is paired yet. Get a one-time code, then type it in Mould3r." : "Get a one-time code to pair another app.";
    if (hint != m_pairHint->GetLabel()) m_pairHint->SetLabel(hint);
    if (m_copyCode->IsShown() != open || m_code->IsShown() != open)
    {
        m_code->Show(open);
        m_copyCode->Show(open);
        m_pair->SetLabel(open ? "Cancel" : "Pair an app");
        m_pair->SetBackgroundColour(open ? Style::BtnSecondary : Style::BtnSecondarySelected);
        m_pair->Refresh();
        m_code->GetParent()->Layout();
    }
    SetEnabled(m_pair, ServerRunning());
}

void ServerWindow::RefreshJobs()
{
    std::vector<JobServer::JobView> jobs;
    if (m_server) jobs = m_server->Jobs();
    const auto now = JobServer::Clock::now();
    auto seconds = [](JobServer::Clock::duration d) { return std::chrono::duration<double>(d).count(); };

    // ---- The one running
    const JobServer::JobView* running = nullptr;
    size_t waiting = 0;
    for (const auto& j : jobs)
    {
        if (j.status.stage == Stage::Running) running = &j;
        waiting += j.status.stage == Stage::Queued || j.status.stage == Stage::AwaitingInput;
    }
    KeepAwake(running || waiting);
    m_currentId = running ? running->status.id : std::string();
    wxString text = "Nothing running";
    if (running)
    {
        text = Kind(running->status.type) + ", " + Duration(seconds(now - running->started));
        if (running->status.fraction >= 0.0) text += wxString::Format(", %.0f%%", 100.0 * running->status.fraction);
        if (waiting) text += wxString::Format("  (%zu waiting)", waiting);
    }
    if (m_current->GetLabel() != text) m_current->SetLabel(text);
    if (m_gauge->IsShown() != (running != nullptr))
    {
        m_gauge->Show(running != nullptr);
        m_cancel->Show(running != nullptr);
        m_gauge->GetParent()->Layout();
    }
    if (running && running->status.fraction >= 0.0) m_gauge->SetValue((int)std::lround(1000.0 * std::clamp(running->status.fraction, 0.0, 1.0)));
    else if (running) m_gauge->Pulse();

    // ---- The list, newest first; redrawn only when something in it changed
    wxString all;
    std::vector<wxArrayString> rows;
    for (auto it = jobs.rbegin(); it != jobs.rend(); ++it)
    {
        const auto& j = *it;
        wxArrayString r;
        r.Add(U(j.status.id.substr(0, 6)));
        r.Add(Kind(j.status.type));
        r.Add(U(j.from));
        r.Add(State(j.status));
        r.Add(wxDateTime(JobServer::Clock::to_time_t(j.created)).FormatISOTime());
        const bool started = j.started.time_since_epoch().count() != 0, over = j.ended.time_since_epoch().count() != 0;
        r.Add(started && over ? Duration(seconds(j.ended - j.started)) : wxString());
        r.Add(Bytes(j.inputBytes));
        r.Add(j.status.stage == Stage::Finished ? Bytes(j.status.resultBytes) : wxString());
        r.Add(U(j.status.detail));
        all += wxJoin(r, '|') + "\n";
        rows.push_back(r);
    }
    if (all == m_shownJobs) return;
    m_shownJobs = all;
    m_list->Freeze();
    m_list->DeleteAllItems();
    for (size_t i = 0; i < rows.size(); ++i)
    {
        m_list->InsertItem((long)i, rows[i][0]);
        for (int k = 1; k < (int)rows[i].size(); ++k) m_list->SetItem((long)i, k, rows[i][(size_t)k]);
        if (rows[i][3] == "Failed") m_list->SetItemTextColour((long)i, wxColour(0xFF, 0x9A, 0x9A));
    }
    m_list->Thaw();
}

void ServerWindow::Log(const wxString& line)
{
    const wxString stamped = wxDateTime::Now().Format("%Y-%m-%d %H:%M:%S  ") + line;
    m_log->AppendText(stamped + "\n");
    if (m_log->GetNumberOfLines() > 2000) m_log->Remove(0, m_log->XYToPosition(0, 500));

    // Also kept on disk; one older file is kept when it grows past 1 MB.
    const wxString file = m_dataFolder + wxFILE_SEP_PATH + "server.log";
    if (wxFileName::GetSize(file) != wxInvalidSize && wxFileName::GetSize(file) > 1000000) wxRenameFile(file, file + ".old", true);
    wxLogNull quiet;
    wxFFile f;
    if (f.Open(file, "ab")) f.Write(stamped + "\r\n", wxConvUTF8);
}

// ---- The test job ------------------------------------------------------------------------
void ServerWindow::StartTestJob()
{
    if (!ServerRunning() || m_testJob) return;
    const SampleJob::Case c = SampleJob::Plate(false);
    m_testFiles = std::make_unique<SimJob::Files>(fs::path(m_dataFolder.ToStdWstring()) / "test", "test");
    std::string error;
    if (Flow3D::WriteFillInput(m_testFiles->in, c.mesh, c.bc, c.setup, error))
        m_testJob = RemoteJobRunner(m_identity, "the server", "127.0.0.1", m_server->Port(), m_identity->Fingerprint()).Start(SimJob::Type::Fill3D, *m_testFiles, error);
    if (!m_testJob)
    {
        m_testFiles->RemoveAll();
        Log("Test: couldn't start: " + U(error));
        return;
    }
    Log("Test: sending a sample 3D fill to this server...");
}

void ServerWindow::FollowTestJob()
{
    if (!m_testJob) return;
    const SimJob::Status st = m_testJob->Poll();
    if (!SimJob::Ended(st.state)) return;
    m_testJob.reset();
    wxString verdict = U(st.detail);
    bool ok = false;
    if (st.state == SimJob::State::Finished)
    {
        const SampleJob::Case c = SampleJob::Plate(false);
        Flow3D::FillResult r;
        std::string error;
        if (!Flow3D::ReadFillOutput(m_testFiles->out, c.mesh, c.bc, c.setup, r, error)) verdict = U(error);
        else if (!r.ok) verdict = U(r.message);
        else
        {
            // What this case gives in Mould3r itself: 0.518 s, 6.66 MPa.
            ok = std::fabs(r.endTimeS - 0.518) < 0.005 && std::fabs(r.maxInletMPa - 6.66) < 0.07;
            verdict = wxString::Format("filled in %.3f s at %.2f MPa, solved in %.1f s", r.endTimeS, r.maxInletMPa, r.stats.totalSeconds);
            if (!ok) verdict += " (expected 0.518 s at 6.66 MPa)";
        }
    }
    m_testFiles->RemoveAll();
    Log((ok ? "Test PASSED: " : "Test FAILED: ") + verdict);
}

void ServerWindow::CopyDebugInfo()
{
    wxString s;
    s << kTitle << " " << M3S_VERSION_STRING << " (built " << __DATE__ << ")\n"
      << "System: " << wxGetOsDescription() << ", " << (int)std::thread::hardware_concurrency() << " threads, "
      << wxString::Format("%.0f GB", (double)PhysicalMemory() / 1e9) << " memory\n"
      << "wxWidgets: " << wxVERSION_NUM_DOT_STRING << "\n"
      << "3D mesher: " << (HasMesher() ? "included" : "not included") << "\n"
      << "Protocol: " << M3Net::kProtocol << "\n"
      << "Identity: " << (m_identity ? U(m_identity->Fingerprint().substr(0, 12)) : wxString("none")) << ", " << (int)m_shownPeers.size() << " paired\n"
      << "State: " << m_state->GetLabel() << ", " << m_address->GetLabel() << "\n\n"
      << "Jobs (id | type | from | state | received | took | sent | result | note)\n" << m_shownJobs << "\n"
      << "Log\n" << m_log->GetValue();
    if (!wxTheClipboard->Open()) return;
    wxTheClipboard->SetData(new wxTextDataObject(s));
    wxTheClipboard->Close();
    Log("Debug info copied");
}

// ---- Settings -----------------------------------------------------------------------------
void ServerWindow::LoadSettings()
{
    wxFileName::Mkdir(m_dataFolder, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL);
    wxFileConfig c("", "", m_dataFolder + wxFILE_SEP_PATH + "settings.ini", "", wxCONFIG_USE_LOCAL_FILE);
    m_name = c.Read("Name", wxGetHostName());
    m_port = (int)c.ReadLong("Port", M3Net::kDefaultPort);
    m_network = c.ReadBool("Network", false);
    m_toldAboutTray = c.ReadBool("ToldAboutTray", false);
}

void ServerWindow::SaveSettings()
{
    wxFileConfig c("", "", m_dataFolder + wxFILE_SEP_PATH + "settings.ini", "", wxCONFIG_USE_LOCAL_FILE);
    c.Write("Name", m_name);
    c.Write("Port", (long)m_port);
    c.Write("Network", m_network);
    c.Write("ToldAboutTray", m_toldAboutTray);
    c.Flush();
}
