#pragma once
// ===========================================================================
// ServerWindow — the compute server's window: start / stop, where it can be
// reached, which apps are paired with it, what it is running, and what has
// happened.
//
// It only shows and steers; the work is JobServer's (core/m3net), on its own
// threads. A timer reads the server's state a few times a second; the server's
// log lines arrive from its threads through a queue.
//
// Closing the window leaves the server running, with an icon near the clock.
// ===========================================================================
#include <wx/wx.h>

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "JobServer.h"
#include "LocalJobRunner.h"

class RoundedButton;
class ServerTrayIcon;
class wxCheckBox;
class wxGauge;
class wxListCtrl;

class ServerWindow : public wxFrame
{
public:
    ServerWindow();
    ~ServerWindow() override;

    void Reveal();        // from the tray icon
    void ToggleServer();
    void Quit();          // asks first if a job is running
    void UseNetwork(bool on);   // accept other PCs; restarts the server
    bool ServerRunning() const { return m_server && m_server->Running(); }

private:
    wxPanel* Card(wxWindow* parent, wxSizer* into, const wxString& title, wxSizer*& body, int proportion = 0);
    void BuildUi();
    void StartServer();
    void StopServer();
    void RefreshState();       // everything that changes by itself
    void RefreshAddress();
    void RefreshJobs();
    void RefreshPairing();
    void TogglePairing();      // open a code, or withdraw it
    void RemovePaired();
    void Log(const wxString& line);
    void WriteQueuedLog();
    void OnClose(wxCloseEvent& e);
    void StartTestJob();
    void FollowTestJob();
    void CopyDebugInfo();
    bool JobActive() const;

    // Settings, identity, pairings, log and job files: %LOCALAPPDATA%\Mould3rServer.
    void LoadSettings();
    void SaveSettings();

    wxString m_name;
    int      m_port = M3Net::kDefaultPort;
    bool     m_network = false;

    wxString                         m_dataFolder;
    uint64_t                         m_memoryLimit = 0;
    std::unique_ptr<LocalJobRunner>  m_runner;   // outlives the server
    std::unique_ptr<JobServer>       m_server;
    std::shared_ptr<const Identity>  m_identity;
    std::shared_ptr<PeerList>        m_peers;

    std::mutex            m_logMutex;      // the server's threads write, the timer reads
    std::vector<wxString> m_logQueue;

    // The test job, sent to our own server as Mould3r would send one.
    std::unique_ptr<SimJob::Files> m_testFiles;
    std::unique_ptr<SimJob::Job>   m_testJob;

    wxIcon          m_icon;
    ServerTrayIcon* m_tray = nullptr;
    bool            m_toldAboutTray = false;
    bool            m_quitting = false;
    wxTimer         m_timer;
    wxString        m_shownJobs;           // what the list shows, to redraw only on change

    wxPanel*       m_dot = nullptr;
    wxStaticText*  m_state = nullptr;
    RoundedButton* m_startStop = nullptr;
    wxTextCtrl*    m_nameBox = nullptr;
    wxTextCtrl*    m_portBox = nullptr;
    wxStaticText*  m_address = nullptr;
    wxString       m_firstAddress;         // what Copy copies
    int            m_addressAge = 0;       // timer ticks since we looked
    wxCheckBox*    m_networkBox = nullptr;
    RoundedButton* m_copyAddress = nullptr;
    wxStaticText*  m_code = nullptr;       // the open pairing code; never logged
    RoundedButton* m_copyCode = nullptr;
    RoundedButton* m_pair = nullptr;
    wxStaticText*  m_pairHint = nullptr;
    wxListCtrl*    m_paired = nullptr;
    RoundedButton* m_remove = nullptr;
    std::vector<Peer> m_shownPeers;        // what m_paired shows
    std::vector<Peer> m_peersBefore;       // when the code was opened
    wxStaticText*  m_current = nullptr;
    wxGauge*       m_gauge = nullptr;
    RoundedButton* m_cancel = nullptr;
    wxListCtrl*    m_list = nullptr;
    wxTextCtrl*    m_log = nullptr;
    RoundedButton* m_test = nullptr;
    std::string    m_currentId;
};
