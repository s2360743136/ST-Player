#pragma once

#include <QDialog>
#include <QString>

#include <optional>
#include <vector>

#include "recorder/recorder.h"

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QRadioButton;
class QScreen;

namespace mp::ui {

// 录制设置对话框。录屏：选屏幕或区域、帧率、画质、声音、鼠标指针、保存位置；
// 录音：选声音来源、格式、保存位置。上次的选择会记住。
class RecordDialog : public QDialog {
    Q_OBJECT

public:
    enum class Mode { Screen, Audio };

    explicit RecordDialog(Mode mode, QWidget* parent = nullptr);

    // 用户点"开始"后的设置（含按当前时间生成的保存路径）
    [[nodiscard]] const RecordOptions& options() const noexcept { return options_; }
    // 开始录制后是否把播放器窗口最小化（免得录进画面里）
    [[nodiscard]] bool minimize_on_start() const;

    // 校验通过才关闭，否则在对话框下方提示
    void accept() override;

private:
    void build_screen_rows(QFormLayout* form);
    void build_audio_rows(QFormLayout* form);
    void choose_region();
    void choose_folder();
    void update_region_label();
    void load_settings();
    void save_settings() const;
    [[nodiscard]] QString unique_output_path() const;
    [[nodiscard]] QScreen* selected_qscreen() const;

    Mode mode_;
    std::vector<ScreenInfo> screens_;
    std::optional<CaptureRegion> region_;  // 物理像素，相对所选屏幕的左上角
    std::string region_screen_;            // 区域属于哪块屏幕（换了屏幕区域就作废）
    RecordOptions options_;

    QComboBox* screen_combo_ = nullptr;
    QRadioButton* full_screen_radio_ = nullptr;
    QRadioButton* region_radio_ = nullptr;
    QLabel* region_label_ = nullptr;
    QComboBox* fps_combo_ = nullptr;
    QComboBox* quality_combo_ = nullptr;
    QComboBox* format_combo_ = nullptr;
    QCheckBox* system_check_ = nullptr;
    QCheckBox* mic_check_ = nullptr;
    QCheckBox* cursor_check_ = nullptr;
    QCheckBox* minimize_check_ = nullptr;
    QLineEdit* folder_edit_ = nullptr;
    QLabel* error_ = nullptr;
};

}  // namespace mp::ui
