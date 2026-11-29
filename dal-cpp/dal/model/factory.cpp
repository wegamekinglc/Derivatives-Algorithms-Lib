//
// Created by wegam on 2026/1/21.
//

#include <dal/model/factory.hpp>

namespace Dal {
    template std::unique_ptr<AAD::Model_<AAD::ForwardOverReverseNumber_>>
    CreateModel<AAD::ForwardOverReverseNumber_>(const Handle_<ModelData_>& model_data);
} // namespace Dal
